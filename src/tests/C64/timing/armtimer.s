; SPDX-License-Identifier: GPL-3.0-or-later
; armtimer.s - Armalyte's title-screen anti-tamper check at 1MHz: a raster IRQ that must come at the same cycle of
; every frame (to within the window below), while the main program multiplexes sprites by polling $D012.
;
; The game (2026-12-07, VICE): the IRQ at raster $F9 reads CIA1 timer B: LDX $DC06 / BMI wipe / LDY $DC07 / BNE wipe,
; then STA #$19 -> $DC0F (one-shot, force load, start; latch $4D07 = one PAL frame + one line). In VICE X is $4E-$52
; every frame. If a frame's IRQ comes >~80 cycles late (the timer underflowed: $DC07 = $4D) or >~47 early (X >= $80)
; compared with the frame before, it wipes $E000-$FFFF and jams: the title screen's messages flash, then it freezes.
; Its multiplexer polls $D012 with sprites on and badlines, finishing at lines $D9-$E0.
;
; Here: 8 sprites in 4 bands, moved by polling $D012 (lines $56, $7E, $A6, $D0), then the loop waits for line $D8
; and starts again; the raster IRQ at $F9 takes it in the middle of that polling, as in the game. FRAMES frames.
;
; Load and RUN (tools/c64term.py load armtimer.prg --run --exit 90). Result at $D7FF: $00 pass, $FF fail.
;   $C000/$C001 frames that would have wiped (lo/hi), $C002 min X, $C003 max X, $C004 last bad X, $C005 its Y ($DC07)
;   $C006 = $A5 done, $C008/$C009 frames checked
;   $C100+X / $C200+X how many frames read X (lo / hi)

RES   = $C000
HLO   = $C100
HHI   = $C200
.ifndef FRAMES
FRAMES = 3000               ; ~60s
.endif
SPRPTR = $0340 / 64         ; sprite data at $0340 (block 13)

        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0     ; 10 SYS2061
basic_end:
        .word 0

        .segment "CODE"
start:  sei
        lda #$7F                 ; no CIA IRQs/NMIs
        sta $DC0D
        sta $DD0D
        lda $DC0D
        lda $DD0D
        lda #0
        sta $DC0E                ; stop CIA1 timer A (the KERNAL's)
        tax                      ; clear the results
:       sta RES,x
        sta HLO,x
        sta HHI,x
        inx
        bne :-
        sta frames
        sta frames+1
        lda #$FF
        sta RES+2                ; min
        sta first

        ldx #63                  ; sprite data: solid
        lda #$FF
:       sta $0340,x
        dex
        bpl :-
        ldx #7
:       lda #SPRPTR
        sta $07F8,x
        lda #1
        sta $D027,x
        txa                      ; X 40, 64, ... 208
        asl
        asl
        asl
        asl
        asl
        adc #40
        pha
        txa
        asl
        tay
        pla
        sta $D000,y
        dex
        bpl :-
        lda #0
        sta $D010
        sta $D017
        sta $D01D
        sta $D01B
        sta $D01C
        lda #$40
        jsr sety
        lda #$FF
        sta $D015

        lda #$35                 ; RAM under the KERNAL: our own hardware IRQ vector
        sta $01
        lda #<irq
        sta $FFFE
        lda #>irq
        sta $FFFF

        lda #$07                 ; CIA1 timer B: latch $4D07, one-shot, stopped (the IRQ starts it)
        sta $DC06
        lda #$4D
        sta $DC07
        lda #$08
        sta $DC0F

        lda #$1B                 ; screen on, YSCROLL 3: badlines
        sta $D011
        lda #$F9
        sta $D012
        lda #1
        sta $D01A
        sta $D019
        cli

; The multiplexer: like the game's, polls $D012 with sprites on until ~$D8, then waits for the next frame.
loop:   ldx #$56
        jsr wline
        lda #$68
        jsr sety
        ldx #$7E
        jsr wline
        lda #$90
        jsr sety
        ldx #$A6
        jsr wline
        lda #$B8
        jsr sety
        ldx #$D0
        jsr wline
        lda #$40
        jsr sety
        ldx #$D8
        jsr wline
        lda frames+1
        cmp #>FRAMES
        bcc loop
        lda frames
        cmp #<FRAMES
        bcc loop

        sei
        lda #0
        sta $D01A
        sta $D015
        lda #1
        sta $D019
        lda #$37
        sta $01
        lda #0
        sta $DC0F
        lda frames
        sta RES+8
        lda frames+1
        sta RES+9
        lda RES
        ora RES+1
        beq :+
        lda #$FF
:       sta $D7FF
        lda #$A5
        sta RES+6
        lda #$25                 ; the KERNAL's 60Hz timer A back (PAL: $4025), its IRQ on
        sta $DC04
        lda #$40
        sta $DC05
        lda #$11
        sta $DC0E
        lda #$81
        sta $DC0D
        cli
        rts

wline:                           ; wait for line X (below 256: $D011 bit 7 clear)
:       cpx $D012
        bne :-
        bit $D011
        bmi :-
        rts

sety:   ldx #14                  ; all 8 sprites' Y = A
:       sta $D001,x
        dex
        dex
        bpl :-
        rts

; The raster IRQ at $F9: the game's check, then restart the one-shot.
irq:    pha
        txa
        pha
        tya
        pha
        ldx $DC06
        ldy $DC07
        lda #$19                 ; one-shot, force load, start
        sta $DC0F
        lda #1
        sta $D019
        lda first                ; the first frame: the timer wasn't running
        beq check
        lda #0
        sta first
        beq done
check:  inc frames
        bne :+
        inc frames+1
:       cpy #0
        bne bad
        cpx #$80
        bcs bad
        inc HLO,x
        bne :+
        inc HHI,x
:       cpx RES+2
        bcs :+
        stx RES+2
:       cpx RES+3
        bcc done
        stx RES+3
        bcs done
bad:    stx RES+4
        sty RES+5
        inc RES
        bne done
        inc RES+1
done:   pla
        tay
        pla
        tax
        pla
        rti

first:  .byte 0
frames: .word 0
