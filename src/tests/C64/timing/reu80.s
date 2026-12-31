; SPDX-License-Identifier: GPL-3.0-or-later
; reu80.s - REU transfers while the 80 columns show: the data here, the picture from the board's console.
;
; The CPU is stopped for a whole transfer, and the board's once-a-line jobs for the 80 column picture ran only between
; the CPU's instructions: during a transfer the picture fell apart. (Now looked at before each byte's bus op:
; 6502/w80plan.h, w80ReuSlotBody(). The transfer waits for them as it does in a badline.)
;
; Each pass: a new pattern at $2000-$2FFF (4KB) -> REU $00000 -> $4000 -> REU $01000 -> $6000, compared with $2000.
; 200 passes. The picture: while it runs, the console's !w80 pair must say that every line sampled is right (the
; side borders' $D016 writes in cycles 56 and 57).
;
; The board, 2026-12-24, 6510 at 64MHz, lines right: before 1583 of 1904, with the jobs 1875 of 1875. No bytes wrong
; in either. NOTE: on firmware without the fix the picture breaks up and flickers for as long as this runs.
;
; Needs an REU (128KB up). Load it with the 80 columns off (!w80 off; the load's checksum fails with them on), then
; !w80 on and RUN. Result at $D7FF: $00 pass, $FF fail.
;   $C000/1 passes, $C002/3 bytes wrong, $C0FF = $A5 done

RES    = $C000
PASSES = 200

        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0     ; 10 SYS2061
basic_end:
        .word 0

        .segment "CODE"
start:  lda #0
        ldx #3
:       sta RES,x
        dex
        bpl :-
        sta RES+$FF

pass:   lda #$20                 ; the pattern: another one each pass
        sta put+2
        ldy #16
        ldx #0
fill:   txa
        eor RES
        adc put+2
put:    sta $2000,x
        inx
        bne fill
        inc put+2
        dey
        bne fill

        lda #$20                 ; A: the C64's page, X: the REU's, Y: the command
        ldx #$00
        ldy #$90                 ; C64 -> REU
        jsr xfer
        lda #$40
        ldx #$00
        ldy #$91                 ; REU -> C64
        jsr xfer
        lda #$40
        ldx #$10
        ldy #$90
        jsr xfer
        lda #$60
        ldx #$10
        ldy #$91
        jsr xfer

        lda #$20
        sta want+2
        lda #$60
        sta got+2
        ldy #16
        ldx #0
want:   lda $2000,x
got:    cmp $6000,x
        beq :+
        inc RES+2
        bne :+
        inc RES+3
:       inx
        bne want
        inc want+2
        inc got+2
        dey
        bne want

        inc RES
        lda RES
        cmp #PASSES
        bne pass

        lda #$A5
        sta RES+$FF
        lda RES+2
        ora RES+3
        beq :+
        lda #$FF
:       sta $D7FF
        rts

xfer:   sta $DF03
        stx $DF05
        lda #0
        sta $DF02
        sta $DF04
        sta $DF06
        sta $DF07                ; $1000 bytes
        sta $DF09
        sta $DF0A
        lda #$10
        sta $DF08
        sty $DF01
        rts
