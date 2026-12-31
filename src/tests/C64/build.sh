# SPDX-License-Identifier: GPL-3.0-or-later

echo "Build C64 tests..."

build() {
    echo "Building loadable C64 PRG ${1}..."
    cl65 -t c64 -C c64-asm.cfg -u __EXEHDR__ $1.s -o $1.prg

    echo "Building C64 program ${1} for address ${2}..."
    cl65 -t none $1.s --start-addr $2 -o $1.o
    ../../C64Prg/generate.sh $1.o $(echo $1 | tr '[:lower:]' '[:upper:]') > $1.h
}

build badlines 49152
build screen_ram_test 49252
