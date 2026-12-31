# SPDX-License-Identifier: GPL-3.0-or-later

set -e
echo "Build C64 programs..."

build() {
    echo "Building C64 program ${1}..."
    # Note the 1st two parts of the PRG files are the load address. 
    # These bytes can be ignored if placing directly in memory!
    cl65 -t c64 -C c64-asm-cart.cfg $1.s -o $1.prg
    ./generate.sh $1.prg $(echo $1 | tr '[:lower:]' '[:upper:]') > $1.h
}

build copy_char_rom

# The original silent bootstrap stays in SRAM. The larger version lives in flash.
cl65 -t c64 -C c64-asm-cart.cfg --asm-define BOOT_JINGLE=1 copy_char_rom.s -o boot_sid.prg
./generate.sh boot_sid.prg BOOT_SID | sed 's/static const/static constexpr/; s/BOOT_SID\[\]/BOOT_SID[] __attribute__((section(".flashdata.bootSid")))/' > boot_sid.h
