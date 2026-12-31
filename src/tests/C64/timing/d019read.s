; SPDX-License-Identifier: GPL-3.0-or-later
; d019read.s - turbo I/O reads around badlines with sprite DMA (Metal Dust: a CIA IRQ read $D019 as $FF, took
; its raster path and the scoreboard split ran at line $6D/$75, two lines after a badline, inside the sprites).
;
; VIC IRQs off ($D01A = 0): $D019 bit 7 is then always 0, so any read with bit 7 set is a byte the VIC fetched,
; not the register. Sprites 0 and 2-6 on (as the game: sprite 1 and 7 off) over lines SPR_Y+1..SPR_Y+21, the screen
; on (badlines). A tight loop reads $D019 for SECONDS seconds (as frames).
;
; Load and RUN (tools/c64term.py load d019read.prg --run --exit 30). Result at $D7FF: $00 pass, $FF fail.
;   $C000-$C002 bad reads (24 bit), $C003 the last bad value, $C004 its line ($D012 read just after), $C006 = $A5 done
;   $C100-$C1FF bad reads per line (8 bit, saturating)

FRAMES = 500              ; ~10s
SPR_Y  = $64              ; as the game's ship (sprite 0); the others at +$0E as its GET READY text
SPR_Y2 = $72
.ifndef SPR_ON
SPR_ON = $7D
.endif
;              ; sprites 0, 2-6

.ifndef D011V
D011V = $1B
.endif
RES  = $C000
LINE = $C100
VAL  = $C200              ; bad reads by value
CYC  = $C300              ; bad reads by CIA2 timer A (the cycle in the line)
ZP_FR = $F7

        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0     ; 10 SYS2061
basic_end:
        .word 0

        .segment "CODE"
        .p816
        .a8
        .i8
start:  sei
.ifdef SLOW
        sta $D07A               ; the SuperCPU's 1MHz (cycle exact)
.endif
        lda #0
        sta $D01A
        lda #$FF
        sta $D019
        ldx #0
        lda #0
:       sta RES,x
        sta LINE,x
        sta VAL,x
        sta CYC,x
        inx
        bne :-
        lda #<FRAMES
        sta ZP_FR
        lda #>FRAMES
        sta ZP_FR+1
        lda #D011V               ; screen on, YSCROLL 3 (as the game: badlines at lines with bits 0-2 = 3)
        sta $D011
        ldx #0                  ; sprite data: each row $A1 $A2 $A3 (which of the three fetches a bad read saw)
:       lda #$A1
        sta $3E00,x
        lda #$A2
        sta $3E01,x
        lda #$A3
        sta $3E02,x
        inx
        inx
        inx
        cpx #63
        bne :-
        lda #$F8                ; pointers: $3E00
        ldx #7
:       sta $07F8,x
        dex
        bpl :-
.ifdef FILLSCR
        ldx #0                  ; the screen full of FILLSCR (a reverse space $A0: its bitmap is all $FF)
        lda #FILLSCR
:       sta $0400,x
        sta $0500,x
        sta $0600,x
        sta $06E8,x
        inx
        bne :-
.endif
        lda #SPR_Y
        sta $D001
        lda #SPR_Y2
        sta $D005
        sta $D007
        sta $D009
        sta $D00B
        sta $D00D
        lda #80
        ldx #0
:       sta $D000,x
        clc
        adc #24
        inx
        inx
        cpx #16
        bne :-
        lda #SPR_ON
        sta $D015
:       lda $D012               ; CIA2 timer A: one line (63 cycles), started at a line's start
        cmp #$30
        bne :-
:       cmp $D012
        beq :-
        lda #62
        sta $DD04
        lda #0
        sta $DD05
        lda #$11
        sta $DD0E

loop:   lda $D019
        tay
        and #$F0
        cmp #$70                ; IRQs off: $70-$7F (the collision flags may be set)
        bne bad
        lda $D011               ; a frame ends at bit 8 going 1 -> 0 (tracked in $F6)
        and #$80
        cmp $F6
        beq loop
        sta $F6
        cmp #0
        bne loop
        lda ZP_FR
        bne :+
        dec ZP_FR+1
:       dec ZP_FR
        lda ZP_FR
        ora ZP_FR+1
        bne loop
        jmp done

bad:    ldx $DD04               ; the cycle in the line (CIA2 timer A: 62..0, started at a line's start)
        lda CYC,x
        cmp #$FF
        beq :+
        inc CYC,x
:       tya
        sta RES+3
        tax
        lda VAL,x
        cmp #$FF
        beq :+
        inc VAL,x
:
        ldx $D012
        stx RES+4
        lda LINE,x
        cmp #$FF
        beq :+
        inc LINE,x
:       inc RES
        bne loop
        inc RES+1
        bne loop
        inc RES+2
        jmp loop

done:
.ifdef SLOW
        sta $D07B
.endif
        lda #0
        sta $D015
        lda #$A5
        sta RES+6
        lda RES
        ora RES+1
        ora RES+2
        beq pass
        lda #$FF
        sta $D7FF
        lda #2
        sta $D020
        cli
        rts
pass:   lda #0
        sta $D7FF
        lda #5
        sta $D020
        cli
        rts
