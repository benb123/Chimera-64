; SPDX-License-Identifier: GPL-3.0-or-later
; spr0first.s - sprite 0's first data byte on its first DMA line, with the CPU held by RDY (BA) through the notice.
;
; The question (tools/pio_feed_sim.py --late-ba): if sprite 0's BA fell only in PHI2 of cycle 55 on its first DMA
; line, the board's BA monitor, which looks in PHI1, would count the 3 notice cycles from 56 and give an
; IRQ_RW_BEGIN in cycle 58, when the VIC has the bus for sprite 0's first data byte (s-access, cycle 58 PHI2): a read
; held by RDY, tried again on every IRQ_RW_BEGIN, would drive its address onto the bus then. It passes on the board
; (brkdma.s: the notice is 55-57 there, as on a real 6510).
;
; Sprite 0 is all $00 (transparent) over a screen of reversed spaces (every pixel set), so the VIC's sprite-
; background collision bit ($D01F bit 0) must never be set: a wrong byte fetched for the sprite would set it. The
; CPU waits on $D012 (a read every cycle: held through every sprite 0 notice). Cases: sprite 0 alone at Y values
; whose first DMA line (line Y: the VIC compares Y in cycle 55) is and isn't a badline, sprites 0-7, then sprite 0
; Y-expanded (the same first line). FRAMES frames each.
;
; Load and RUN (tools/c64term.py load spr0first.prg --run --exit 60). Result at $D7FF: $00 pass, $FF fail.
;   $C000+c frames of case c with a collision; $C010+c the first $D01F seen set (case c); $C0FF = $A5 done

RES    = $C000
FRAMES = 100
NCASE  = 4
SPRBLK = 13                      ; sprite data at $0340 (all $00)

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
        sta $D017
        sta $D01D
        sta $D01C
        sta $D01B                ; sprites in front
        tax
:       sta RES,x
        inx
        bne :-
        ldx #$3F                 ; sprite data: transparent
        lda #0
:       sta $0340,x
        dex
        bpl :-
        ldx #0                   ; the screen: reversed spaces (every pixel set), light blue
:       lda #$A0
        sta $0400,x
        sta $0500,x
        sta $0600,x
        sta $06E8,x
        lda #14
        sta $D800,x
        sta $D900,x
        sta $DA00,x
        sta $DAE8,x
        inx
        bne :-
        lda #$1B                 ; screen on, YSCROLL 3 (badlines: lines % 8 = 3)
        sta $D011
        lda #$15                 ; screen $0400, upper case characters
        sta $D018
        ldx #7
:       lda #SPRBLK
        sta $07F8,x
        txa
        asl
        tay
        asl
        asl
        asl
        asl
        adc #40
        sta $D000,y              ; X: 40 + 32n
        lda #1
        sta $D027,x
        dex
        bpl :-
        lda #0
        sta $D010

        ldx #0                   ; case
cloop:  stx case
        lda ymask,x
        ldy #14
:       sta $D001,y              ; every sprite's Y
        dey
        dey
        bpl :-
        lda enmask,x
        sta $D015
        lda expmask,x
        sta $D017
        lda #FRAMES
        sta frames
floop:  jsr bottom
        lda $D01F                ; (clears it)
        jsr top
        jsr bottom
        lda $D01F
        sta seen
        and #1
        beq fnext
        ldx case
        inc RES,x
        lda RES+$10,x
        bne fnext
        lda seen
        sta RES+$10,x
fnext:  dec frames
        bne floop
        ldx case
        inx
        cpx #NCASE
        bne cloop

        lda #0
        sta $D015
        ldx #NCASE-1
        lda #0
:       ora RES,x
        dex
        bpl :-
        cmp #0
        beq :+
        lda #$FF
:       sta $D7FF
        lda #$A5
        sta RES+$FF
        cli
        rts

bottom: lda $D011                ; line 250-255 (below the sprites, outside the display)
        bmi bottom
        lda $D012
        cmp #250
        bcc bottom
        rts
top:    lda $D011                ; line 0-49 of the next frame
        bmi top
        lda $D012
        cmp #50
        bcs top
        rts

case:   .byte 0
frames: .byte 0
seen:   .byte 0
; Y = the first DMA line. $66: not a badline; $63: a badline (BA LOW to cycle 54 already); $96: not a badline.
ymask:  .byte $66, $63, $96, $66
enmask: .byte $01, $01, $FF, $01
expmask:.byte $00, $00, $00, $01
