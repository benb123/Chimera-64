; SPDX-License-Identifier: GPL-3.0-or-later
; mdsplit.s - Metal Dust's scoreboard split, as the game does it (65816 native mode, SuperCPU turbo).
;
; Taken from the running game (2026-12-18, the "Get Ready" screen): the native IRQ vector ($FFEE) is a handler that
; checks $D019 first: a raster IRQ is acknowledged, CLI, then jumps to the split code; otherwise it's CIA1's timer A
; (every 90 cycles, ~11kHz) playing 4-bit samples: a long read from SuperRAM and three SID writes. The split at line
; $D1 waits for $D012 to change (unless it's already $D2 or later), then makes 23 I/O writes ending with $D011.
; In the game the split jumps up every few seconds.
;
; Load and RUN (tools/c64term.py load mdsplit.prg --run --exit 60). Result at $D7FF: $00 pass, $FF fail.
;   $C000 how many different entry lines, $C001 how many different end lines, $C005 fail bits (1 entry, 2 end)
;   $C006 = $A5 when done
;   $C100-$C13F / $C140-$C17F the split handler's entry line - $D0 (lo / hi), 1500 frames (~30s)
;   $C200-$C23F / $C240-$C27F the line after its last write - $D0 (lo / hi)
;   $C300-$C31F / $C320-$C33F CIA2 timer A at the last write (cycle in the line: 63 - n), lo / hi

FRAMES     = 1500
SPLIT_LINE = $D1
SPR_Y      = $C4         ; sprites cover lines $C5-$D9
SPR_ON     = $FF
SAMPLE_BANK = 1           ; SuperRAM bank the samples come from

RES   = $C000
HENTL = $C100
HENTH = $C140
HENDL = $C200
HENDH = $C240
HCYCL = $C300
HCYCH = $C320

FRCNT = $02               ; the frame counter the main loop waits on ($9A46 in the game)
ZP_FR = $F7               ; frames left (16 bit)
ZP_S  = $1C               ; the sample pointer (24 bit, as the game: $1C-$1E)
ZP_NIB = $1F
ZP_SMP = $20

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
        lda #$7F
        sta $DC0D
        sta $DD0D
        lda $DC0D
        lda $DD0D
        lda #0
        sta $D01A
        sta $D015
        sta $D418               ; SID volume 0: the sample writes stay silent
        lda #$FF
        sta $D019
        ldx #0
        lda #0
:       sta RES,x
        sta HENTL,x
        sta HENDL,x
        sta HCYCL,x
        inx
        bne :-
        stz FRCNT
        lda #<FRAMES
        sta ZP_FR
        lda #>FRAMES
        sta ZP_FR+1
        stz ZP_S
        stz ZP_S+1
        lda #SAMPLE_BANK
        sta ZP_S+2
        stz ZP_NIB

        lda #$35                ; KERNAL out: the vectors are RAM
        sta $01
        lda #<irq
        sta $FFEE               ; native IRQ
        sta $FFFE
        lda #>irq
        sta $FFEF
        sta $FFFF
        lda #<split1
        sta rjmp+1
        lda #>split1
        sta rjmp+2

        ; CIA2 timer A: a 63 cycle (one line) counter, started at a line's start: its value tells the cycle
:       lda $D012
        cmp #$30
        bne :-
:       cmp $D012
        beq :-
        lda #62
        sta $DD04
        lda #0
        sta $DD05
        lda #$11                ; force load, start, continuous
        sta $DD0E

        lda $D011
        and #$7F
        sta $D011
        lda #SPLIT_LINE
        sta $D012
        lda #$59                ; CIA1 timer A: $0059, as the game
        sta $DC04
        lda #0
        sta $DC05
        lda #$01
        sta $DC0E
        lda #$81
        sta $DC0D
        bit $DC0D
        lda #$FF
        sta $D019
        lda #1
        sta $D01A

        clc
        xce                     ; native mode, as the game
        sep #$30
        cli

main:   lda FRCNT               ; the game's main loop: wait for the next frame, then work
:       cmp FRCNT
        beq :-
        ldx #120                ; some work (~1/3 of a frame at 20MHz)
mwork:  ldy #40
:       lda $4000,y
        sta $4100,y
        dey
        bne :-
        dex
        bne mwork
        lda ZP_FR
        ora ZP_FR+1
        bne main

        sei
        sec
        xce                     ; emulation mode again
        lda #0
        sta $D01A
        lda #$7F
        sta $DC0D
        sta $DD0D
        lda #$FF
        sta $D019
        lda #$37
        sta $01
        lda #$25                ; KERNAL's timer A (PAL)
        sta $DC04
        lda #$40
        sta $DC05
        lda #$11
        sta $DC0E
        lda #$81
        sta $DC0D
        lda $DC0D
        lda #$1B
        sta $D011
        lda #$15
        sta $D018
        lda #$C8
        sta $D016
        lda $DD00
        ora #3
        sta $DD00
        lda #15
        sta $D418

        ldx #0                  ; count the different lines
        ldy #0
:       lda HENTL,x
        ora HENTH,x
        beq :+
        iny
:       inx
        cpx #$40
        bne :--
        sty RES+0
        ldx #0
        ldy #0
:       lda HENDL,x
        ora HENDH,x
        beq :+
        iny
:       inx
        cpx #$40
        bne :--
        sty RES+1
        lda RES+0
        cmp #3
        bcc :+
        lda RES+5
        ora #1
        sta RES+5
:       lda RES+1
        cmp #2
        bcc :+
        lda RES+5
        ora #2
        sta RES+5
:       lda #$A5
        sta RES+6
        lda RES+5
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

; ---- the game's IRQ handler ($81A6) ----
irq:    rep #$30
        .a16
        .i16
        pha
        phx
        phy
        sep #$30
        .a8
        .i8
        lda $D019
        bmi raster
        bit $DC0D
        jmp cia
raster: sta $D019
        cli
rjmp:   jmp split1              ; (self-modified, as the game's)
iret:   rep #$30
        .a16
        .i16
        ply
        plx
        pla
        rti
        .a8
        .i8

; ---- CIA1 timer A: 4-bit samples ($8649, $874D) ----
cia:    lda ZP_NIB
        eor #1
        sta ZP_NIB
        beq lo
        lda [ZP_S]              ; a new byte: the high nibble now, the low one next time
        sta ZP_SMP
        lsr a
        lsr a
        lsr a
        lsr a
        bra cnib
lo:     lda ZP_SMP
        and #$0F
        rep #$30
        .a16
        inc ZP_S                ; the next byte (the bank wraps to itself)
        sep #$30
        .a8
cnib:   asl a
        adc #$20
        tax
        lda $C400,x
        sta $D404
        lda $C440,x
        sta $D40B
        lda $C480,x
        sta $D412
        jmp iret

; ---- the split at line $D1 ($9A6E) ----
split1: sei
        lda $D012
        cmp #SPLIT_LINE+1
        bcs :++
:       cmp $D012
        beq :-
:       ldx $D012               ; (the entry line: here rather than first, so the wait stays the game's)
        lda #$6B
        sta $D011
        stz $D021
        stz $D015
        stz $D000
        stz $D002
        stz $D004
        stz $D006
        stz $D008
        stz $D00A
        stz $D00C
        stz $D00E
        stz $D010
        lda $DD00               ; (the game writes 0: the VIC bank; the same value here)
        sta $DD00
        lda #$C8
        sta $D016
        lda #$15
        sta $D018
        lda #$FB
        sta $D001
        sta $D003
        sta $D005
        sta $D007
        sta $D009
        sta $D00B
        sta $D00D
        sta $D00F
        lda #$3B
        sta $D011
        ldy $DD04               ; the cycle in the line
        lda $D012
        sec
        sbc #$D0
        and #$3F
        phx
        tax
        inc HENDL,x
        bne :+
        inc HENDH,x
:       tya
        and #$3F
        tax
        inc HCYCL,x
        bne :+
        inc HCYCH,x
:       pla
        sec
        sbc #$D0
        and #$3F
        tax
        inc HENTL,x
        bne :+
        inc HENTH,x
:       cli
        lda #$FF
        sta $D012
        lda #<split2
        sta rjmp+1
        lda #>split2
        sta rjmp+2
        jmp iret

; ---- line $FF ($9AE5): the playfield again, the frame counter ----
split2: lda #$1B
        sta $D011
        lda #SPR_Y              ; sprites on over the split's lines, as the game's (their DMA at each line's start)
        sta $D001
        sta $D003
        sta $D005
        sta $D007
        sta $D009
        sta $D00B
        sta $D00D
        sta $D00F
        lda #SPR_ON
        sta $D015
        lda #$15
        sta $D018
        lda #6
        sta $D021
        inc FRCNT
        lda ZP_FR
        bne :+
        dec ZP_FR+1
:       dec ZP_FR
        lda #SPLIT_LINE
        sta $D012
        lda #<split1
        sta rjmp+1
        lda #>split1
        sta rjmp+2
        jmp iret
