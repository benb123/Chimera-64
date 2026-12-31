#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later

# piosim must be in your PATH; pioasm comes from the firmware's build.
export PATH=$PATH:$(cd "$(dirname "$0")/.." && pwd)/src/build/pioasm

#--------------------------------------------------------------------------
# Files
#--------------------------------------------------------------------------
HEX_FILE="pio_rd_wr_byte.hex"
INPUT_FILE="in.csv"
OUTPUT_FILE="out.csv"
ASM_FILE="asm.out"

#--------------------------------------------------------------------------
# Simulation
#--------------------------------------------------------------------------
CYCLES=120             # Number of simulation cycles
#STEP="--step"          # Single-step simulation (leave empty to disable)

#--------------------------------------------------------------------------
# Input pins
#--------------------------------------------------------------------------
FIRST_INPUT_PIN=8      # First input GPIO
NUM_INPUT_PINS=8       # Number of input GPIOs

#--------------------------------------------------------------------------
# Output pins
#--------------------------------------------------------------------------
FIRST_OUTPUT_PIN=7     # First output GPIO
NUM_OUTPUT_PINS=25     # Number of output GPIOs

#--------------------------------------------------------------------------
# SET pins
#--------------------------------------------------------------------------
FIRST_SET_PIN=4        # First SET GPIO
NUM_SET_PINS=2         # Number of SET GPIOs

#--------------------------------------------------------------------------
# Side-set pins
#--------------------------------------------------------------------------
FIRST_SIDE_PIN=3       # First side-set GPIO
NUM_SIDE_PINS=1        # Number of side-set GPIOs
OPTIONAL_SIDESET="--sideOpt"

#--------------------------------------------------------------------------
# Shift register configuration
#--------------------------------------------------------------------------
ISR_SHIFT_DIR="L"      # ISR shift direction (L/R)
AUTOPUSH_BITS=8        # Enable autopush after this many bits

OSR_SHIFT_DIR="R"      # OSR shift direction (L/R)
AUTOPULL_BITS=32      
# Uncomment to enable autopull
#OPTIONAL_AUTOPULL="--autopull $AUTOPULL_BITS"

#--------------------------------------------------------------------------
# Miscellaneous
#--------------------------------------------------------------------------
JMP_PIN=2              # JMP PIN index
STATUS_SEL="T"         # MOV STATUS source (T/R)
STATUS_LEVEL=1         # MOV STATUS comparison level (1-4)

# !!! CHECK THIS if the PIO program changes!
START_PC=25

pioasm -o hex ../src/pio_rd_wr_byte.pio pio_rd_wr_byte.hex

#--------------------------------------------------------------------------
# Derive our input file
#--------------------------------------------------------------------------

# Clear file.
: > $INPUT_FILE

pioadd() {
  echo "$*" >> $INPUT_FILE
}

# TX FIFO READ Format:
# 31..28 (must be 0s),
# 27 must be 1 (_GAME dir),
# bit 26 is _GAME_PHI2,
# bit 25 is 0 for READ,
# 24..9 16 bit Address A15 A14 A13 A12 A11 A10 A9 A8 A7 A6 A5 A4 A3 A2 A1 A0 
# 8..1 8 bit padding Data 0 0 0 0 0 0 0 0 
# 0 _GAME_PHI1 (1 when address is being set)
RADDR_BIN="1000000000000001"
READ_BYTE_BIN="0000110${RADDR_BIN}000000001"
READ_BYTE=`printf '0x%X\n' "$((2#$READ_BYTE_BIN))"`

# TX FIFO WRITE Format:
# 31..27 (set to 0),
# bit 26 is _GAME_PHI2,
# bit 25 is 1 for WRITE,
# 24..9 16 bit Address A15 A14 A13 A12 A11 A10 A9 A8 A7 A6 A5 A4 A3 A2 A1 A0 
# 8..1 8 bit Data D7 D6 D5 D4 D3 D2 D1 D0 
# 0 _GAME_PHI1 (1 when address is being set)
WADDR_BIN="1000000000000011"
DATA_BIN="10101010"
WRITE_BYTE_BIN="0000011${WADDR_BIN}${DATA_BIN}1"
WRITE_BYTE=`printf '0x%X\n' "$((2#$WRITE_BYTE_BIN))"`

# INPUT GPIOs:
#.define BA              2 ; This is pulled LOW by the VIC-II max 3 cycles prior to AEC going low. Our notice period.
#.define PHI2            1 ; Clock

# Header
pioadd "cycle, gpio,    irq,    txfifo_push, txfifo_val, rxfifo_pop"
pioadd "10,    0x00000004,   0x00,   1,           $READ_BYTE, 0" # PHI2 LOW  (VICII cycle)
#pioadd "10,    0x00000004,   0x00,   1,           $WRITE_BYTE, 0" # PHI2 LOW  (VICII cycle)
pioadd "20,    0x00000004,   0x00,   0,           0,          0"
pioadd "40,    0x00000006,   0x00,   0,           0,          0" # PHI2 HIGH (CPU cycle)
pioadd "80,    0x00000004,   0x00,   0,           0,          0" # VICII cycle 
pioadd "120,   0x00000006,   0x00,   0,           0,          0" # CPU cycle

#--------------------------------------------------------------------------
# Run simulator
#--------------------------------------------------------------------------

perl -pi -e 'chomp if eof' $INPUT_FILE # Remove last empty line.

piosim \
    --hex $HEX_FILE \
    --in $INPUT_FILE \
    --out "$OUTPUT_FILE" \
    --trace stderr \
    --asm "$ASM_FILE" \
    --cycles "$CYCLES" \
    $STEP \
    --iIn "$FIRST_INPUT_PIN" \
    --nIn "$NUM_INPUT_PINS" \
    --iOut $FIRST_OUTPUT_PIN \
    --nOut $NUM_OUTPUT_PINS \
    --iSet "$FIRST_SET_PIN" \
    --nSet "$NUM_SET_PINS" \
    --iSide "$FIRST_SIDE_PIN" \
    --nSide "$NUM_SIDE_PINS" \
    $OPTIONAL_SIDESET \
    --isrDir "$ISR_SHIFT_DIR" \
    --autopush "$AUTOPUSH_BITS" \
    --osrDir "$OSR_SHIFT_DIR" \
    $OPTIONAL_AUTOPULL \
    --jmpPin "$JMP_PIN" \
    --statusSel "$STATUS_SEL" \
    --statusN "$STATUS_LEVEL" \
    --line $START_PC