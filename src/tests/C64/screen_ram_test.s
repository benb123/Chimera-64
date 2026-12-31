; SPDX-License-Identifier: GPL-3.0-or-later
; 6502 Assembler program to copy C64 screen RAM to REU and back using DMA
; This is done in a repeating pattern synced by scan line so that discrepencies are visible in cycle timing!

; Constants
SCREEN_RAM_START = $0400 + 40  ; Start address of C64 screen RAM (leave first line for status)
SCREEN_RAM_SIZE = 40 * 24      ; Size of C64 screen RAM
REU_RAM_START = $0000          ; Start address of REU RAM

; REU_CTRL_REG bits
REU_EXEC     = $80
REU_AUTOLOAD = $20
REU_NOFF00   = $10

; REU_CTRL_REG - DMA Transfer Types
DMA_C64_TO_REU = $00
DMA_REU_TO_C64 = $01
DMA_SWAP = $02
DMA_VERIFY = $03

; Extended mode magic number for lower 6 bits of REU_ADDR_CTRL
REU_EXTENDED_MAGIC = %010101

; REU Register Labels
REU_CTRL_REG = $DF01  ; DMA control register

C64_SRC_LOW  = $DF02  ; C64 source address low byte
C64_SRC_HIGH = $DF03  ; C64 source address high byte

REU_DST_LOW  = $DF04  ; DMA destination address low byte
REU_DST_HIGH = $DF05  ; DMA destination address high byte
REU_DST_3MSB = $DF06  ; DMA destination address high byte

REU_LEN_LOW   = $DF07  ; DMA length low byte
REU_LEN_HIGH  = $DF08  ; DMA length high byte
REU_ADDR_CTRL = $DF0A

; Extended mode registers
REU_EXT_FRAME_CYCLE_LSB = $DF0B ; The frame cycle from
REU_EXT_FRAME_CYCLE_MSB = $DF0C ; 0 .. 19655 for PAL (total 19656 cycles per frame, 63 for each of the 312 lines).

.segment "CODE"

; Entry point
@START:
    SEI         ; Disable interrupts

    LDA #REU_EXTENDED_MAGIC
    STA REU_ADDR_CTRL ; inc both addresses (0)

    ; Copy C64 screen RAM to REU using DMA
    LDA #<SCREEN_RAM_START
    STA C64_SRC_LOW   ; Set REU source address low byte
    LDA #>SCREEN_RAM_START
    STA C64_SRC_HIGH  ; Set REU source address high byte

    LDA #<REU_RAM_START
    STA REU_DST_LOW   ; Set REU destination address low byte
    LDA #>REU_RAM_START
    STA REU_DST_HIGH  ; Set REU destination address high byte
    LDA #0
    STA REU_DST_3MSB  ; 3 MSB of REU address.

    LDA #<SCREEN_RAM_SIZE
    STA REU_LEN_LOW   ; Set REU transfer length low byte
    LDA #>SCREEN_RAM_SIZE
    STA REU_LEN_HIGH  ; Set REU transfer length high byte

DoneFrame:

;    LDA #$0C
;WaitFCMSB:
;    CMP REU_EXT_FRAME_CYCLE_MSB
;    BNE WaitFCMSB

;    LDA #$8D
;WaitFCLSB:
;    CMP REU_EXT_FRAME_CYCLE_LSB       ; 4 cycles
;    BNE WaitFCLSB ; 2 cycles

    LDA #255
WaitEOFRaster:
    CMP $D012
    BNE WaitEOFRaster

    LDA #61
WaitRaster2:
    CMP $D012       ; 4 cycles
    BNE WaitRaster2 ; 2 cycles

; 61 x 63 = 0x0BD0 (PETSCII 'L') and 5th line + 8 chars indented.

    ; Store the Frame cycle counter to the screen RAM in the Top-left corner in a way we can track wobble.
    ; Should be LSB of approx 3+ on the first line. Writing the MSB as the char.
    LDA REU_EXT_FRAME_CYCLE_MSB ; 4 cycles
    LDX REU_EXT_FRAME_CYCLE_LSB ; 4 cycles
    STA $0400,X                 ; 5 cycles

    LDY #1
NextDMA:

    LDA #REU_EXEC | REU_AUTOLOAD | REU_NOFF00 | DMA_C64_TO_REU ; Set REU control register (DMA from CPU to REU)
    NOP
    NOP
    NOP
    NOP
    NOP
    NOP
    INC $D021
    STA REU_CTRL_REG  ; Store value in REU control register
    DEC $D021

    LDA #160
WaitRaster3:
    CMP $D012
    BNE WaitRaster3

    LDA #REU_EXEC | REU_AUTOLOAD | REU_NOFF00 | DMA_REU_TO_C64 ; Set REU control register  (DMA from REU to CPU)
    NOP
    NOP
    NOP
    NOP
    NOP
    NOP
    NOP
    NOP
    NOP
    NOP
    NOP
    NOP
    NOP
    NOP
    INC $D021
    STA REU_CTRL_REG  ; Store value in REU control register
    DEC $D021

    DEY
    BNE NextDMA

    JMP DoneFrame

;    CLI        ; Enable interrupts
;    RTS        ; Return from subroutine
