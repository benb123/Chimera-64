// SPDX-License-Identifier: GPL-3.0-or-later
// ESP-HushWiFi for an ESP-01, as released (github.com/benb123/ESP-HushWifi, MIT; the libraries in it: ESP-HushWiFi-LICENCES.txt).
// Placed by ld/section_extra_post_end.incl at ESP_IMAGE_FLASH_OFFSET (espRom.h: EspImage). For a new version: the file's name
// and the version's (X.Y), here and in CMakeLists.txt.
.section .espimage, "a", %progbits
.balign 4
.word 0x31505345                      // "ESP1"
.word espImageEnd - espImageStart
1: .asciz "1.8"
.space 8 - (. - 1b)
espImageStart:
.incbin "ESP-HushWiFi-1.8.bin"
espImageEnd:
.balign 4
