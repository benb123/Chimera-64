// SPDX-License-Identifier: GPL-3.0-or-later
// An ESP-01 wired to the board as its WiFi modem (hardware guide: ESP-01.md): its firmware, ESP-HushWiFi, comes with ours.
//   J2 TX, RX = the ESP-01's RX, TX     J3 X (GPIO 7) = its GPIO0     J1 CSn (GPIO 13) = its CH_PD (EN): LOW is off
#pragma once
#define ESP_FLASH __attribute__((long_call))
ESP_FLASH void espEarly(bool modem);     // the pins, as early in the boot as can be. MODEM: the saved settings have one on RX/TX
ESP_FLASH void espAfterMenu();           // the menu was left with the modem on RX/TX: has it our firmware? Asks, and installs it
