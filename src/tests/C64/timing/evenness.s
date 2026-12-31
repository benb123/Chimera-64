; SPDX-License-Identifier: GPL-3.0-or-later
; evenness.s - does the turbo CPU run evenly in real time, and take IRQs promptly? (Metal Dust's raster splits:
; the throttle once ran ~50us bursts and then paused, with IRQs held off: splits came late, timed code stalled.)
;
; Load and RUN (tools/c64term.py load evenness.prg --run --exit 20). Result at $D7FF (the VICE test convention):
; $00 = pass, $FF = fail. Details in RAM for tools/c64test.py:
;   $C000 chunk min, $C001 chunk max (us), $C002 chunks over CHUNK_SLACK above the min
;   $C003 IRQ latency min, $C004 IRQ latency max (us, from timer B's underflow to the handler's first read)
;   $C005 which part failed: bit 0 evenness, bit 1 IRQ latency, bit 2 the long run, bit 3 the split; $C006 = $A5 when done; $C007 IRQ jitter
;   $C100-$C1FF each chunk's time (us), $C200-$C23F each IRQ's latency (us)
;   $C00A how many different lines the split reached (part 4); $C700-$C77F / $C780-$C7FF its histogram
;   $C400-$C4FF / $C500-$C5FF the long run's histogram: how many chunks took n us (lo / mid; $C600-$C6FF hi)
;
; 1. Evenness: the screen blanked (no badlines: the I/O reads never wait for the VIC), 256 chunks of the same RAM
;    loop (400 cycles: ~20us at 20MHz) each timed by CIA1 timer A (1MHz, real time). A pause shows as a long chunk.
; 2. IRQ latency: CIA1 timer B one-shot (IRQ_US us), started next to a read of timer A; the IRQ handler's first
;    instruction reads timer A again. Latency = elapsed - IRQ_US. KERNAL out ($01 = $35): the handler is at $FFFE.
;
; Turbo speeds only: at 1MHz a chunk is 400us, more than timer A's low byte holds.

CHUNK_SLACK = 6        ; us a chunk may take above the fastest one (the throttle's pauses are <= ~3us by design)
IRQ_MAX     = 14       ; us: the worst IRQ latency allowed (it includes a constant ~7us: the start's reads)
IRQ_JITTER  = 4        ; us: max - min allowed (an IRQ noticed only at the next branch: up to a NOP run's time)
IRQ_US      = 200      ; timer B's count
CHUNK_LOOPS = 80       ; x 5 cycles (DEX/BNE) = 400 cycles

RES   = $C000
CHUNK = $C100
LAT   = $C200
HISTLO = $C400
HISTHI = $C500
HISTX  = $C600
SPLITL = $C700
SPLITH = $C780
PHISTL = $C800
PHISTM = $C900
PHISTH = $CA00

ZP_T0  = $FB
ZP_N   = $FC
ZP_A   = $FD
ZP_HIT = $FE
ZP_PASS = $FA
ZP_HI  = $F9
ZP_FR  = $F7
ZP_P   = $F0   ; 3 bytes: a long pointer
ZP_Y   = $F3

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
        sta $DC0D               ; CIA1 IRQs off
        sta $DD0D               ; CIA2 NMIs off
        lda $DC0D
        lda $DD0D
        lda #0
        sta $D01A               ; VIC IRQs off
        sta $D015               ; sprites off
        lda #$FF
        sta $D019
        lda #0
        ldx #0
clr:    sta RES,x
        sta CHUNK,x
        sta LAT,x
        inx
        bne clr
        lda #$FF
        sta RES+0               ; min = $FF
        sta RES+3
        lda #0
        sta RES+1
        sta RES+4

        lda $D011
        and #$EF                ; DEN off: no badlines from the next frame
        sta $D011
        jsr wait_frame
        jsr wait_frame

        lda #$FF                ; timer A: free running from $FFFF, 1 count per C64 cycle
        sta $DC04
        sta $DC05
        lda #$11                ; force load, start, continuous
        sta $DC0E

; ---- 1. evenness ----
        ldy #0
chunk:  lda $DC04
        sta ZP_T0
        ldx #CHUNK_LOOPS
loop:   dex
        bne loop
        lda ZP_T0
        sec
        sbc $DC04               ; timer A counts down: start - end = us taken
        sta CHUNK,y
        cmp RES+0
        bcs :+
        sta RES+0
:       cmp RES+1
        bcc :+
        sta RES+1
:       iny
        bne chunk

        ldy #0                  ; chunks over min + CHUNK_SLACK
        ldx #0
count:  lda CHUNK,y
        sec
        sbc RES+0
        cmp #CHUNK_SLACK+1
        bcc :+
        inx
:       iny
        bne count
        stx RES+2
        cpx #0
        beq :+
        lda RES+5
        ora #1
        sta RES+5
:

; ---- 3. a long run (~10s): rare stalls (every few seconds) ----
; The same chunk 10 x 65536 times, each one's time counted in a histogram (8 bits: a stall over 255us shows
; modulo 256).
        lda #0
        tax
:       sta HISTLO,x
        sta HISTHI,x
        sta HISTX,x
        inx
        bne :-
        lda #10
        sta ZP_PASS
pass3:  ldy #0
        lda #0
        sta ZP_HI
p3chunk:
        lda $DC04
        sta ZP_T0
        ldx #CHUNK_LOOPS
p3loop: dex
        bne p3loop
        lda ZP_T0
        sec
        sbc $DC04
        tax
        inc HISTLO,x            ; a histogram of the chunk times (24 bit counts)
        bne p3next
        inc HISTHI,x
        bne p3next
        inc HISTX,x
p3next: iny
        bne p3chunk
        inc ZP_HI
        bne p3chunk
        dec ZP_PASS
        bne pass3

; ---- 5. SuperRAM (banks 1-2: PSRAM, behind the same QSPI controller and cache as the flash) ----
; Chunks of 32 long indirect reads, each chunk on a new page (most miss the cache), 10 x 256 x 256 of them; each
; chunk's time in a histogram at $C800 (lo) / $C900 (mid) / $CA00 (hi).
        lda #0
        tax
:       sta PHISTL,x
        sta PHISTM,x
        sta PHISTH,x
        inx
        bne :-
        lda #0
        sta ZP_P
        sta ZP_P+1
        lda #1
        sta ZP_P+2              ; bank 1
        lda #10
        sta ZP_PASS
p5pass: lda #0
        sta ZP_HI
        ldy #0
p5chunk:
        sty ZP_Y
        lda $DC04
        sta ZP_T0
        ldy #0
        ldx #32
p5loop: lda [ZP_P],y
        tya
        clc
        adc #8
        tay
        dex
        bne p5loop
        lda ZP_T0
        sec
        sbc $DC04
        tax
        inc PHISTL,x
        bne :+
        inc PHISTM,x
        bne :+
        inc PHISTH,x
:       inc ZP_P+1              ; the next page
        bne :+
        lda ZP_P+2              ; banks 1, 2, 1, 2, ...
        eor #3
        sta ZP_P+2
:       ldy ZP_Y
        iny
        bne p5chunk
        inc ZP_HI
        bne p5chunk
        dec ZP_PASS
        bne p5pass

; ---- 2. IRQ latency ----
        lda #$35                ; KERNAL and BASIC out, I/O in: the IRQ goes straight to $FFFE
        sta $01
        lda #<irq
        sta $FFFE
        lda #>irq
        sta $FFFF
        lda #0
        sta ZP_N
irqtest:
        lda #<IRQ_US
        sta $DC06
        lda #>IRQ_US
        sta $DC07
        lda #$82                ; timer B IRQ on
        sta $DC0D
        lda $DC0D
        lda #0
        sta ZP_HIT
        cli
        lda #$19                ; timer B: force load, start, one-shot
        sta $DC0F
        lda $DC04
        sta ZP_T0
wait:   .repeat 256
        nop                     ; straight-line code: the IRQ must still be taken within an instruction or two
        .endrepeat
        lda ZP_HIT
        beq wait_far
        jmp waited
wait_far:
        jmp wait
waited:
        sei
        lda ZP_T0
        sec
        sbc ZP_A                ; us from the start to the handler
        sec
        sbc #<IRQ_US            ; less the count: the latency (and the start's few us)
        ldy ZP_N
        sta LAT,y
        cmp RES+3
        bcs :+
        sta RES+3
:       cmp RES+4
        bcc :+
        sta RES+4
:       inc ZP_N
        lda ZP_N
        cmp #64
        beq irqdone
        jmp irqtest
irqdone:

        lda #$7F
        sta $DC0D
        lda $DC0D

; ---- 4. Metal Dust's split: a raster IRQ every frame, the screen on, fixed timed code, then the line read ----
; Line SPLIT_LINE's IRQ; the handler runs SPLIT_LOOPS x 5 cycles (~50us at 20MHz), then reads $D012: the line
; reached is counted ($C700 + line - SPLIT_LINE, 16 bit: $C700 lo / $C780 hi), 500 frames (~10s) while the main
; code runs straight-line NOPs. Every frame should reach the same line (or two neighbours: the cycle it ends on).
SPLIT_LINE  = 200
SPLIT_LOOPS = 200
        lda #0
        ldx #0
:       sta SPLITL,x
        inx
        bne :-
        lda $D011
        ora #$10                ; the screen on: badlines, as in a game
        and #$7F                ; raster bit 8 = 0
        sta $D011
        lda #SPLIT_LINE
        sta $D012
        lda #<rirq
        sta $FFFE
        lda #>rirq
        sta $FFFF
        lda #<500
        sta ZP_FR
        lda #>500
        sta ZP_FR+1
        lda #$FF
        sta $D019
        lda #1
        sta $D01A               ; raster IRQ on
        cli
busy:   .repeat 64
        nop
        .endrepeat
        lda ZP_FR
        ora ZP_FR+1
        bne busy
        sei
        lda #0
        sta $D01A
        lda #$FF
        sta $D019
        ldx #0                  ; the lines reached: fail if more than 2 different ones
        ldy #0
:       lda SPLITL,x
        ora SPLITH,x
        beq :+
        iny
:       inx
        bpl :--
        sty RES+10
        cpy #3
        bcc :+
        lda RES+5
        ora #8
        sta RES+5
:
        lda #$37
        sta $01
        lda RES+4
        cmp #IRQ_MAX+1
        bcs irqbad
        sec
        sbc RES+3
        sta RES+7               ; jitter
        cmp #IRQ_JITTER+1
        bcc irqok
irqbad: lda RES+5
        ora #2
        sta RES+5
irqok:
        lda $D011
        ora #$10                ; the screen back on
        sta $D011
        lda #$A5
        sta RES+6
        lda RES+5
        beq pass
        lda #$FF
        sta $D7FF
        lda #2                  ; red border: failed
        sta $D020
        cli
        rts
pass:   lda #0
        sta $D7FF
        lda #5                  ; green border: passed
        sta $D020
        cli
        rts

irq:    pha                     ; (the first read must come first: it's the measurement)
        lda $DC04
        sta ZP_A
        lda $DC0D               ; acknowledge
        lda #1
        sta ZP_HIT
        pla
        rti

rirq:   pha                     ; Metal Dust's split, in short
        txa
        pha
        ldx #SPLIT_LOOPS
:       dex
        bne :-
        lda $D012
        sec
        sbc #SPLIT_LINE
        and #$7F
        tax
        inc SPLITL,x
        bne :+
        inc SPLITH,x
:       lda #$FF
        sta $D019               ; acknowledge
        lda ZP_FR
        bne :+
        dec ZP_FR+1
:       dec ZP_FR
        pla
        tax
        pla
        rti

wait_frame:
:       lda $D011
        bpl :-
:       lda $D011
        bmi :-
        rts
