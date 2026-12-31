; SPDX-License-Identifier: GPL-3.0-or-later
; 6502 Assembler program to copy C64 character ROM to RAM at same position and then configure the all RAM configuration.
; _GAME will be asserted whenever IO space if needed. 
; The intention is that $0314/$0315 IRQ vector is changed on boot to point to the IRQ routine to initiate.

; Constants
CHAR_ROM       = $D000
CHAR_ROM_END   = $E000
ZPPTR          = $50  ; Zero Page ptr used for efficient copy.

.segment "CHIP0"
.segment "HEADERDATA"
.segment "STARTUP"
.segment "ONCE"

.word coldstart            ; coldstart vector
.word warmstart            ; warmstart vector
prefix:
.byte $C3,$C2,$CD,$38,$30  ; "CBM8O". Autostart string

; Entry points
coldstart:
warmstart:

    ; SEI already executed prior cart check.

    stx $d016  ; VIC-II: RES MCM CSEL XSCROLL cleared.

    INC prefix + 5 ; Destroy our cart signature to boot only once! e.g. 0 -> 1

    LDA #11 ; Dark grey while copying the character ROM
    STA 53280

; Page in the Char ROM.
    LDA #$2F
    STA $00
    
    LDA #$33 ; CHAREN = 0, HIRAM = 1, LORAM = 1 ($37 is the default)
    STA $01

; Copy Char ROM to RAM.
    LDY #$00

    LDA #<CHAR_ROM
    STA ZPPTR
    LDA #>CHAR_ROM
    STA ZPPTR+1

LP1:
    LDA (ZPPTR),Y ; from ROM.
    STA (ZPPTR),Y ; to RAM at same location.
    INY
    BNE LP1
    INC ZPPTR+1
    LDA ZPPTR+1
    CMP #>CHAR_ROM_END
    BNE LP1  

; Change colour so bank in IO again!
    LDA #$37       ; CHAREN = 1, HIRAM = 1, LORAM = 1 ($37 is the default)
    STA $01

    jsr $fda3  ; Initialise I/O and CIA timers for Jiffie clock.
;    jsr $fd50 ; Init memory. Rewrite this routine to speed up boot process.
    jsr $fd15  ; Restore Kernal Vectors
;    jsr $ff5b ; Init video

    LDA #12 ; Grey for readback and RAM checks
    STA 53280
.ifdef BOOT_JINGLE
    jsr sidJingle
.endif

; Switch to ALL RAM mode. Asserting _GAME only (Ultimax mode) will page in the IO space. The ROMs are all cached.
    LDA #$34 ; CHAREN = 1, HIRAM = 0, LORAM = 0 ($37 is the default)
    STA $01    

; Now loop until a change is made to the RAM at $0100
; This would be used to return control to the 6510 as the state is known.
    LDA $0100
WaitLoop:
    CMP $0100
    BEQ WaitLoop

    LDA #$37       ; CHAREN = 1, HIRAM = 1, LORAM = 1 ($37 is the default)
    STA $01

    LDA #7; Yellow
    STA 53280

    CLI
    JMP $FCE2 ; Reset vector where we started.

.ifdef BOOT_JINGLE
    .include "boot_sid.inc"
.endif
