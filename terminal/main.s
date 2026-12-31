; SPDX-License-Identifier: GPL-3.0-or-later
; main.s - Chimera-VT's start and main loop. See README.md for the modules.
;
; Memory:
;   $0200-$07FF tables, buffers
;   $0801-$2FFF code    $3000-$3FFF font (left and right halves, a page for each pixel row)
;   $4000-$67FF the 5 character sets     $6800-$7FFF the 6 matrices     (VIC bank 1, all of it)
;   $8000-$8EFF a record for each slot, 128 bytes: 80 characters (CP437), then for each cell a byte: bits 0-3 colour,
;               4 left character reversed, 5 right one, 6 left underlined, 7 right one
;   $8F00 variables     $9000-$BFFF scrollback without a REU: 96 records     $C000-$CFFF download.s
;   $E000-$EFFF receive buffer
;   $D000-$DFFF (the RAM) the font of the other width
;   $F000-$FBFF the main screen's records while the alternate one shows
;   REU: bank 0 the two fill bytes; from bank 1 the scrollback, 512 records a bank

        .include "chimera-vt.inc"
        .import __LOW_LOAD__, __BOARD_LOAD__, __DLCODE_LOAD__

        .segment "LOADADDR"
        .word $0801
        .segment "EXEHDR"
        .word :+
        .word 10
        .byte $9E, "2061", 0
:       .word 0

        .segment "CODE"
        jmp start
        jmp vresume             ; ($0810: the board, after ESC T again)

; ---- Start ----
; (INIT is only there until the screen memory is cleared)

        .segment "INIT"
start:  cld
        ldx #$FF
        txs
        jsr $FFED               ; SCREEN: are the Chimera-64's 80 columns showing?
        ldy #0
        cpx #80
        bne :+
        ldy #$81
:       lda $E71D               ; or there, behind the C64's screen: its hook in the KERNAL's CHROUT
        cmp #$AD
        bne :+
        lda $E71E
        cmp #$FD
        bne :+
        tya
        ora #1
        tay
:
.ifdef VDCTEST
        ldy #1                  ; (a C128 in C64 mode, for test.py)
.endif
        tya
        pha
        sei
        lda #$7F
        sta $DC0D
        sta $DD0D
        lda $DC0D
        lda $DD0D
        lda #0
        sta $D01A
        cpy #$80                ; ($D011 and the sprites are the board's then)
        bcs :+
        sta $D011
        sta $D015
:
        lda #$35                ; I/O, the rest RAM
        sta $01
        lda #0
        ldx #2
:       sta 0,x
        inx
        bne :-
:       sta $8F00,x
        sta $0200,x
        sta $0300,x
        inx
        bne :-
        .repeat 4, I            ; the LOW segment to its place, before the screen memory is cleared
:       lda __LOW_LOAD__+I*256,x
        sta $0400+I*256,x
        inx
        bne :-
        .endrepeat
        pla
        sta board
        ldp $FFFA, nmi
        lda #$FF
        sta $DC02
        lda #0
        sta $DC03
        lda board               ; ESC T: the REU is the program's that waits
        beq @reu
        lda $D6F5
        bmi @reu
        and #1
        sta swapped
        beq @reu
        lda #$FF                ; the T is still down: no key of ours
        ldx #7
:       sta prevm,x
        dex
        bpl :-
        jsr noreu
        jmp @acia
@reu:   jsr findreu
@acia:
        jsr findacia
        jsr widefont
        jsr rasters
        ldx #0                  ; download.s to its place, its variables 0
        ldy #16
@dl:    lda __DLCODE_LOAD__,x
@dlto:  sta $C000,x
        inx
        bne @dl
        inc @dl+2
        inc @dlto+2
        dey
        bne @dl
        jsr dlinit
        lda board
        beq @go
        ldx #0                  ; the board's driver to its place, and the scrollback after it
        ldy #8
@page:  lda __BOARD_LOAD__,x
@to:    sta $9000,x
        inx
        bne @page
        inc @page+2
        inc @to+2
        dey
        bne @page
        lda hasreu
        bne @go
        lda #>HISTRAM+8
        sta histhi+1
        lda #80
        sta hmax
@go:    jmp screens

        .segment "CODE"
screens:
        ldp wp, SETS            ; the images blank
        ldx #>(MATS-SETS)
        lda #0
        tay
:       sta (wp),y
        iny
        bne :-
        inc wp+1
        dex
        bne :-
        ldp wp, MATS            ; the matrices
        lda #0
        sta t
@mat:   lda #25
        sta cnt
@row:   ldy #0
        lda t
:       sta (wp),y
        clc
        adc #1
        iny
        cpy #40
        bne :-
        lda wp
        clc
        adc #40
        sta wp
        bcc :+
        inc wp+1
:       dec cnt
        bne @row
        ldy #$10                ; (wp is at 1000: the sprites' pointers at 1016)
        lda #30                 ; the cursor, after set 0's 240 characters
        sta (wp),y
        lda wp
        clc
        adc #24
        sta wp
        bcc :+
        inc wp+1
:       lda t
        clc
        adc #40
        sta t
        cmp #240
        bne @mat
        ldx #63                 ; the cursor: 4 by 8
        lda #0
:       sta SETS+1920,x
        dex
        bpl :-
        ldx #21
        lda #$F0
:       sta SETS+1920,x
        dex
        dex
        dex
        bpl :-

        ldx #29
:       txa
        sta slotmap,x
        dex
        bpl :-
        ldx #24
        lda #$80
:       sta dtag,x
        dex
        bpl :-
        ldx #39
        lda #$A0
:       sta d018t,x
        dex
        bpl :-

        lda #15                 ; the bell
        sta $D418
        lda #$40
        sta $D401
        lda #$09
        sta $D405
        lda #$00
        sta $D406

        jsr recwide
        ldp rxr, RXBUF
        lda #3                  ; 19200
        sta baud
        jsr setbaud
        lda #79
        sta lastcol
        lda #1
        sta utf8
        lda board
        beq :+
        bmi @shows
        jsr vicon               ; (from the C64's screen)
        jsr venter
        jmp @on
@shows: jsr vstart
        jmp @on
:       jsr vicon
@on:    jsr reset
        jsr status

        ldp sp1, banner
        jsr emits

        jmp main

; The C64's screen: the VIC and its raster interrupt, the first on the line above row 0
vicon:  sei
        lda #$7F                ; (vdc.s's timer)
        sta $DC0D
        lda $DC0D
        lda $DD02
        ora #3
        sta $DD02
        lda $DD00               ; VIC bank 1
        and #$FC
        ora #2
        sta $DD00
        lda #0
        sta $D020
        sta $D021
        sta $D017
        sta $D01C
        sta $D01D
        lda #12
        sta $D027
        lda #1
        sta $D01B
        lda #$08                ; 40 columns, one colour
        sta $D016
        ldp $FFFE, irq
        lda #<d018t
        sta irqd+1
        lda #0
        sta ri
        lda #50
        sta $D012
        lda #$1B
        sta $D011
        lda #1
        sta $D019
        sta $D01A
        cli
        rts

; ---- The main loop ----

main:   lda frame
        cmp lastfr
        beq :+
        sta lastfr
        jsr tick
:       lda txr
        eor txw
        ora xchar
        beq :+
        jsr txpump
:       lda hview               ; looking at the scrollback: what comes in waits
        ora hview+1
        ora menuon
        bne main
        lda rxr+1               ; how much there is, to the end of its page of the buffer
        cmp irxw+2
        bne @rest
        lda irxw+1
        sec
        sbc rxr
        beq main                ; (or the page has turned since: the next time round)
        bcs @some
@rest:  lda #0
        sec
        sbc rxr
        bne @some
        lda #255
@some:  cmp #32                 ; so many, then the rest again
        bcc :+
        lda #32
:       sta rxn
        jsr emitn
        lda rxr                 ; the next page
        bne main
        ldx rxr+1
        inx
        cpx #>(RXBUF+$1000)
        bcc :+
        ldx #>RXBUF
:       stx rxr+1
        jmp main

; Every frame: the cursor, the keys, the bell, the modem's pause
tick:   lda rtsoff
        ora xoff
        beq @nopause
        lda irxw+2
        sec
        sbc rxr+1
        and #$0F
        cmp #4
        bcs @nopause
        jsr release
@nopause:
        lda bellc
        beq @nobell
        dec bellc
        bne @nobell
        lda #$10
        sta $D404
@nobell:
        jsr scr_cursor
        jsr keys
        cmp #0
        beq @done
        jmp dokey
@done:  rts

        .segment "RODATA"
banner: .byte $1B, "[1;36mChimera-VT", $1B, "[0m  An 80 column VT100 terminal for the Commodore 64", 13, 10, 13, 10, 0
