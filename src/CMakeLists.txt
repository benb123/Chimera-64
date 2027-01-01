# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.13)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17) # Upgraded to C++17 for better RP2350 optimization support


# initialize the SDK based on PICO_SDK_PATH
# note: this must happen before project()
include(pico_sdk_import.cmake)
#set(PICO_BOARD pico_w)
set(project "pico6510")

# Use FLASH or RAM
#set(binaryType "default") 
#set(binaryType "no_flash")
set(binaryType "copy_to_ram")

project(${project})

# initialize the Raspberry Pi Pico SDK
pico_sdk_init()

# The SRAM layout is frozen (tools/layoutcheck.py), and the USB library and the compiler's output are in it: other
# versions don't fit, or move the code that the C64's 1MHz bus timing depends on. See BUILDING.md.
file(STRINGS ${PICO_TINYUSB_PATH}/src/tusb_option.h tusbVersion REGEX "define TUSB_VERSION_(MAJOR|MINOR) ")
if(NOT "${tusbVersion}" MATCHES "MAJOR +0;.*MINOR +17")
  message(FATAL_ERROR "Chimera-64 needs TinyUSB 0.17.0. In your pico-sdk folder: cd lib/tinyusb && git fetch --tags && git checkout 0.17.0")
endif()
if(NOT CMAKE_C_COMPILER_VERSION VERSION_EQUAL 13.3.1)
  message(WARNING "Chimera-64 is built and tested with Arm GNU Toolchain 13.3.Rel1 (GCC 13.3.1), not ${CMAKE_C_COMPILER_VERSION}: "
    "check the result with tools/layoutcheck.py")
endif()

add_executable(${project}
    tests/tests.cpp
    interface/busAccess.cpp
    util/Utils.cpp
    util/logging.cpp
    util/scrn_utils.cpp
    REU/reu.cpp
    psram.cpp         # The WeAct board's QSPI PSRAM, memory mapped (the REU's memory)
    sdcard/sdcard.cpp
    ConsoleStdioDriver.cpp
    #wifi/wifi.c
    main_active.cpp   # Emulator + REU bus mastering.
    resources.cpp
    romConfig.cpp     # ROM library in flash (tools/romcfg.py)
    cart.cpp          # Bank switched cartridges (Final Cartridge III)
    settings.cpp      # Saved options (flash)
    remote.cpp        # '!' console commands: options and reset over USB
    optionsMenu.cpp   # Boot options menu (hold C=)
    boot.cpp          # main()'s calls into the options menu and the emulator (keeps main() the size it was)
    main_passive.cpp  # Boot mode PASSIVE: real 6510 + REU
    #tests/emloop.cpp
    # Remove emulator.cpp when emloop.cpp is in place ^
    emulator.cpp
    emulator6510.cpp
    6502/m65jit.cpp   # The 6510's JIT (its own file: 6502/m65jit_host.h)
    emulator65816.cpp
    emulator65816native.cpp  # ...its native mode in turbo (its own file: see there)
    vicFeed.cpp       # The Ultimax feed's set up (pio_vic_feed.pio). Last: shared inline code is kept from the others
    passiveRomBoot.cpp  # Passive mode's KERNAL/BASIC replacement: set up (flash)
    passiveRom.cpp      # ...and core 1's loop, the shadow 6510 (the CPU overlay's region)
    cart/easyflash.cpp  # EasyFlash carts (flash; cart.cpp hands them on)
    sidCapture.cpp      # The SID Analyser's capture of SID writes (flash; its hook in the CPU overlays). After vicFeed.cpp
    midi/midi.cpp       # MIDI interfaces: the port, interrupts, boot, !midi (flash; its .midihot code is copied to SRAM)
    midi/midiUsb.cpp    # ...on the USB-C port: a USB MIDI device (flash)
    midi/midiMenu.cpp   # ...and their options menu page (flash)
    midi/usbHost.c      # ...for keyboards and synths: TinyUSB's host part, on its own (flash)
    diag.cpp            # The C64 diagnostic: the freeze button held at power on (flash)
    diag6510.cpp        # ...and its program for the real 6510 (flash)
    optionsPage.cpp     # The options menu's page on the C64's screen (flash)
    chimeraVt.cpp       # Chimera-VT's PRG, for ESC T (flash)
    midi/sidMapsData.S  # The SID drums' maps (flash, after the ROM library)
    esp/espInstall.cpp  # Puts the modem firmware on an ESP-01 (flash)
    esp/espImageData.S  # ...that firmware, ESP-HushWiFi (flash, after the maps)
)

# The SID drums' maps, packed from tools/sidmaps/*.map.json
set(sidMapsTool ${CMAKE_CURRENT_LIST_DIR}/../tools)
file(GLOB sidMaps CONFIGURE_DEPENDS ${sidMapsTool}/sidmaps/*.map.json)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/sid_maps.bin
  COMMAND ${Python3_EXECUTABLE} ${sidMapsTool}/sidmapc.py --image ${CMAKE_CURRENT_BINARY_DIR}/sid_maps.bin
  DEPENDS ${sidMaps} ${sidMapsTool}/sidmapc.py ${sidMapsTool}/sidtune.py VERBATIM)
set_source_files_properties(midi/sidMapsData.S PROPERTIES
  OBJECT_DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/sid_maps.bin COMPILE_OPTIONS "-Wa,-I${CMAKE_CURRENT_BINARY_DIR}")

set_source_files_properties(esp/espImageData.S PROPERTIES
  OBJECT_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/esp/ESP-HushWiFi-1.8.bin COMPILE_OPTIONS "-Wa,-I${CMAKE_CURRENT_LIST_DIR}/esp")

set_source_files_properties(midi/usbHost.c PROPERTIES COMPILE_OPTIONS
  "-mlong-calls;-fno-merge-constants;-DNDEBUG;-DCFG_TUSB_CONFIG_FILE=\"midi/usbHostConfig.h\";-I${PICO_TINYUSB_PATH}/src")

# See define PIO_TESTER in code.
#pico_generate_pio_header(${project} ${CMAKE_CURRENT_LIST_DIR}/pio_tester.pio)

# Cold code that runs from flash (ld/section_copy_to_ram_rodata.incl): its calls into SRAM are out of BL's range.
set_source_files_properties(optionsMenu.cpp optionsPage.cpp vicFeed.cpp sidCapture.cpp passiveRomBoot.cpp cart/easyflash.cpp midi/midi.cpp midi/midiUsb.cpp midi/midiMenu.cpp diag.cpp diag6510.cpp esp/espInstall.cpp PROPERTIES COMPILE_OPTIONS "-mlong-calls")

# Strings: the linker merges all the flash files' into one block, in front of vicFeed.cpp's code: this file's moved that
# code 264 bytes, and the 6510's 80 column line jobs at 1MHz went from 0-1 late in 10s to 5-9 (c64test copper80).
set_property(SOURCE sidCapture.cpp midi/midi.cpp midi/midiUsb.cpp midi/midiMenu.cpp optionsPage.cpp esp/espInstall.cpp APPEND PROPERTY COMPILE_OPTIONS "-fno-merge-constants")

pico_generate_pio_header(${project} ${CMAKE_CURRENT_LIST_DIR}/pio_ba_monitor.pio)
pico_generate_pio_header(${project} ${CMAKE_CURRENT_LIST_DIR}/pio_rd_wr_byte.pio)
pico_generate_pio_header(${project} ${CMAKE_CURRENT_LIST_DIR}/pio_sniff_bus.pio)
pico_generate_pio_header(${project} ${CMAKE_CURRENT_LIST_DIR}/pio_vic_feed.pio)  # the Ultimax feed (vicFeed.cpp)

#target_compile_definitions(${project}   PRIVATE PICO_PIO_USE_GPIO_BASE=1)

# The crystal's start: 64ms, not the SDK's 6. After a watchdog reset (a UF2 copied, picotool) the boot ROM has it off, and
# clocks from a crystal not steady yet gave wrong reads from RAM: HardFaults before main(). 10ms still crashed, 15 didn't.
target_compile_definitions(${project} PRIVATE PICO_XOSC_STARTUP_DELAY_MULTIPLIER=64)

target_compile_definitions(${project} PRIVATE
    #PARAM_ASSERTIONS_DISABLE_ALL=1
    # USB stdio: no background task. The SDK's runs tud_task() from a low priority IRQ and, when that finds
    # stdio busy, from a one shot alarm in the default alarm pool, which is core 0's; but core 0 runs the
    # emulation with interrupts off (one costs it a cycle now and then, which broke stable-raster code), so
    # that alarm never fired and USB only progressed inside printf: big outputs wedged the console. Instead the
    # console loops call usbTask() (tud_task()) themselves: core 1's loop (active modes), core 0's (passive,
    # vanilla). The USB IRQ itself (it only queues events) runs on core 1 (core1_entry() in emulator.cpp).
    PICO_STDIO_USB_ENABLE_IRQ_BACKGROUND_TASK=0
    # The console on UART0 too (GPIO 14 TX, 15 RX, the UART aux function: the SWD debug probe's serial port). GPIO 0
    # is the WeAct board's PSRAM chip select.
    PICO_DEFAULT_UART=0
    PICO_DEFAULT_UART_TX_PIN=14
    PICO_DEFAULT_UART_RX_PIN=15
)

 # for our common lwipopts.h files
target_include_directories(${project} PRIVATE
  ${CMAKE_CURRENT_LIST_DIR}
  ${CMAKE_CURRENT_LIST_DIR}/..
)

target_compile_definitions(${project} PRIVATE
  WIFI_SSID=\"${WIFI_SSID}\"
  WIFI_PASSWORD=\"${WIFI_PASSWORD}\"
  TEST_TCP_SERVER_IP=\"${TEST_TCP_SERVER_IP}\"
)

target_compile_options(${project} PRIVATE
    -Wall
    -O2
    #-march=rv32imac_zicsr_zifencei_zba_zbb_zbs_zbkb
    -mcpu=cortex-m33 
    -mthumb
    -save-temps 
    -fverbose-asm
    -Wuninitialized 
    -fno-asynchronous-unwind-tables 
    -fno-dwarf2-cfi-asm
)

# enable usb output
pico_enable_stdio_usb(${project} 1)
# and UART output (GPIO 14/15, see above)
pico_enable_stdio_uart(${project} 1)

target_link_libraries(${project} pico_stdlib pico_multicore hardware_pio hardware_dma hardware_pwm hardware_flash hardware_watchdog hardware_exception pico_malloc hardware_uart)

# The diagnostic's way in, before main() waits for the C64 (boot.cpp)
target_link_options(${project} PRIVATE -Wl,--wrap=stdio_init_all)
# Core 1's start, for the MIDI's interrupts (boot.cpp)
target_link_options(${project} PRIVATE -Wl,--wrap=multicore_launch_core1_with_stack)
# vicFeedStop(), picoReboot()'s first call: the SID drums write what they learned to flash there (midi/midi.cpp).
target_link_options(${project} PRIVATE -Wl,--wrap=_Z11vicFeedStopv)

# create map/bin/hex/uf2 file in addition to ELF.
pico_add_extra_outputs(${project})
# The .bin again without the SID drums' maps: with them it is 11MB, and its padding would erase the ROM library.
add_custom_command(TARGET ${project} POST_BUILD
  COMMAND ${CMAKE_OBJCOPY} -Obinary -R .sidmaps -R .espimage $<TARGET_FILE:${project}> ${CMAKE_CURRENT_BINARY_DIR}/${project}.bin VERBATIM)

# HIGH Overclock requires RAM operation OR critical timing with both cores running...
pico_set_binary_type(${project} ${binaryType})
# The virtual CPUs' code in one shared SRAM region, the booted one copied from flash at boot (ld/, emulator.cpp
# loadCpuOverlay()): frees ~70KB of SRAM in 6510 mode.
pico_add_linker_script_override_path(${project} ${CMAKE_CURRENT_LIST_DIR}/ld GLOB_FILES)
