; SPDX-License-Identifier: GPL-3.0-or-later
; reuspr.s - what sprite DMA costs an REU fetch (REU -> C64) at 1MHz, by number of sprites (reuscroll.s and VICE's
; spriteba: with sprites on, the board's REU transfers came out up to ~30 cycles slower than VICE's per frame).
;
; Screen off (no badlines). One fetch of LEN bytes from the REU into RAM ($C800), started in line SLINE, timed with
; CIA2 timer B (STA $DF01 to LDA $DD06): ~32 lines, the sprites' 21 lines (Y = SLINE + 4) all inside it, so where in
; its line the transfer starts doesn't change what it pays. Sprites 0, then sprite 0, sprites 0-1, ... 0-7 (n = 1..8, $D015 = 2^n - 1), and the odd ones 1, 3, 5, 7 alone, 0+2,
; 0+7. RUNS runs each: all must agree. On a real C64 sprite n's DMA is 2 cycles in its slot plus BA's 3 notice
; cycles before the first sprite of a group (consecutive sprites share one notice).
;
; The board (2026-12-19): stash (CMD $90) as VICE (one cycle more in all); fetch (CMD $91, the default) one cycle
; more than VICE per sprite group per line: it resumes after BA as a stash does. VICE is not proven exact here:
; its picture of VICE's REU/reutiming2/a.prg (REU -> C64, 8 sprites) differs from the real C64's in ~2% of pixels,
; but the board's is visibly further off (the border level with the sprites). The values in `want` are VICE's.
;
; Load and RUN (tools/c64term.py load reuspr.prg --run --exit 30). Needs an REU. Result at $D7FF: $00 pass (runs
; agree and every case matches the VICE values in `want`), $FF fail.
;   $C000+2c / $C001+2c case c's time (cycles, 16 bit: lo/hi), c = 0..NCASE-1 (cases: see `masks`)
;   $C040 runs that disagreed, $C041 cases not as VICE, $C042 the first such case, $C0FF = $A5 done
;   $C100 + 8c + r - 1: case c's run r (r = 8..1, first run at r = 8) time, lo byte

RES   = $C000
DST   = $C800
.ifndef LEN
LEN   = 2000
.endif
.ifndef CMD
CMD   = $91
.endif
.ifndef SLINE
SLINE = $60
.endif
RUNS  = 8
NCASE = 15

        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0     ; 10 SYS2061
basic_end:
        .word 0

        .segment "CODE"
start:  sei
        lda #$7F
        sta $DC0D
        sta $DD0D
        lda $DC0D
        lda $DD0D
        lda #0
        sta $D01A
        sta $D015
        tax
:       sta RES,x
        inx
        bne :-
        lda #$FF
        sta $DD06
        sta $DD07
        lda #0
        sta $DF09
        sta $DF0A
        ldx #$3F                 ; sprites: solid, block 13
        lda #$FF
:       sta $0340,x
        dex
        bpl :-
        ldx #7
:       lda #13
        sta $07F8,x
        txa
        asl
        tay
        asl
        asl
        asl
        asl
        adc #24
        sta $D000,y
        lda #SLINE+4
        sta $D001,y
        dex
        bpl :-
        lda #0
        sta $D010
        sta $D017
        sta $D01B
        sta $D01D
        lda #$0B                 ; screen off
        sta $D011
        lda #$F8
        jsr waitl
        jsr waitl

        lda #0
        sta case
cloop:  ldx case
        lda masks,x
        sta $D015
        lda #RUNS
        sta run
rloop:  jsr timed
        lda case                 ; every run's time (lo) at $C100 + 8 * case + run
        asl
        asl
        asl
        clc
        adc run
        tax
        lda tlo
        sta RES+$100-1,x
        ldx case
        lda run
        cmp #RUNS
        bne :+
        txa                      ; the first run: keep it
        asl
        tay
        lda tlo
        sta RES,y
        lda thi
        sta RES+1,y
        jmp rnext
:       txa                      ; the others: must agree
        asl
        tay
        lda tlo
        cmp RES,y
        bne :+
        lda thi
        cmp RES+1,y
        beq :++
:       inc RES+$40
rnext:
:       dec run
        bne rloop
        inc case
        lda case
        cmp #NCASE
        bne cloop

        lda #0                   ; against VICE
        sta case
vloop:  lda case
        asl
        tay
        lda RES,y
        cmp want,y
        bne :+
        lda RES+1,y
        cmp want+1,y
        beq vnext
:       lda RES+$41
        bne :+
        lda case
        sta RES+$42
:       inc RES+$41
vnext:  inc case
        lda case
        cmp #NCASE
        bne vloop

        lda #0
        sta $D015
        lda #$1B
        sta $D011
        lda RES+$40
        ora RES+$41
        beq :+
        lda #$FF
:       sta $D7FF
        lda #$A5
        sta RES+$FF
        lda #$25                 ; the KERNAL's timer A IRQ back (PAL $4025)
        sta $DC04
        lda #$40
        sta $DC05
        lda #$11
        sta $DC0E
        lda #$81
        sta $DC0D
        cli
        rts

; One fetch of LEN bytes from REU $000000 to DST, started in line SLINE; tlo/thi = cycles from timer start to read.
timed:  lda #<DST
        sta $DF02
        lda #>DST
        sta $DF03
        lda #0
        sta $DF04
        sta $DF05
        sta $DF06
        lda #<LEN
        sta $DF07
        lda #>LEN
        sta $DF08
        lda #SLINE
        jsr waitl
        lda #$19
        sta $DD0F
        lda #CMD                 ; $91: execute, no autoload, REU -> C64 ($90: C64 -> REU)
        sta $DF01
        ldx $DD07
:       lda $DD06
        cpx $DD07                ; the high byte as it was when the low one was read
        beq :+
        ldx $DD07
        jmp :-
:       sta tlo
        stx thi
        lda #$FF                 ; cycles = $FFFF - timer
        sec
        sbc tlo
        sta tlo
        lda #$FF
        sbc thi
        sta thi
        rts

; wait for line A (below 256)
waitl:
:       cmp $D012
        bne :-
        bit $D011
        bmi :-
        rts

masks:  .byte $00, $01, $03, $07, $0F, $1F, $3F, $7F, $FF, $02, $08, $20, $80, $05, $81
; VICE 3.10 x64sc (REU 512KB), 2026-12-19
WANT0 = 2011
WANT1 = 2094
WANT2 = 2136
WANT3 = 2178
WANT4 = 2220
WANT5 = 2262
WANT6 = 2321
WANT7 = 2346
WANT8 = 2388
WANT9 = 2095
WANT10 = 2095
WANT11 = 2095
WANT12 = 2095
WANT13 = 2178
WANT14 = 2178
.ifndef NOWANT
want:   .word WANT0, WANT1, WANT2, WANT3, WANT4, WANT5, WANT6, WANT7, WANT8, WANT9, WANT10, WANT11, WANT12, WANT13, WANT14
.else
want:   .res 2 * NCASE
.endif

case:   .byte 0
run:    .byte 0
tlo:    .byte 0
thi:    .byte 0
