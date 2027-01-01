# SPDX-License-Identifier: GPL-3.0-or-later
# A USB MIDI device for a spare Pico or Pico 2, to test the board as a USB host: see main.c.
#   cmake -S . -B build -DPICO_BOARD=pico2 && cmake --build build
cmake_minimum_required(VERSION 3.13)
set(CMAKE_C_STANDARD 11)
include(../../pico_sdk_import.cmake)
project(usbmidiecho C CXX ASM)
pico_sdk_init()
add_executable(usbmidiecho main.c)
target_include_directories(usbmidiecho PRIVATE ${CMAKE_CURRENT_LIST_DIR})
target_link_libraries(usbmidiecho pico_stdlib pico_unique_id pico_bootrom tinyusb_device)
pico_enable_stdio_usb(usbmidiecho 0)
pico_enable_stdio_uart(usbmidiecho 0)
pico_add_extra_outputs(usbmidiecho)
