; SPDX-License-Identifier: GPL-3.0-or-later
; nmiack.s - an NMI that comes just after the last one's acknowledge ($DD0D read) must be taken.
;
; Turbo Outrun's second tune (2026-12-26, 6510 at 1MHz): its sample player's timer NMI every 111 cycles came within a few cycles
; of the handler's LDA $DD0D. _NMI went HIGH and LOW again between two looks of the CPU core, the edge was missed, and as
; nobody reads $DD0D then, _NMI stayed LOW: no NMI ever again, the samples stopped. The 6510 looks every cycle.
;
; CIA 2's timers A and B, one shot, B's underflow D cycles after A's (D = 8-71: all around the acknowledge), for five
; handlers: the player's LDA $DD0D / LDA zp / RTI; BIT $DD0D and RTI; with a NOP between; with an INC abs between; the
; BIT $DD0D first. REPS
; rounds with the screen on (badlines hold some of the reads). Then: is an interrupt flag left that nobody was told of?
;
; Passes in VICE with both CIA types, and on the 6510 and the 65816 at 1MHz and in turbo (c64term.py opt turbo off, or it runs at 1MHz).
; Lost before (of about 10000): 6510 at 1MHz 1342, 65816 at 1MHz 516, 6510 at 20MHz 4476.
;
; Build:  cl65 -t c64 -C c64-asm.cfg nmiack.s -o nmiack.prg
; Load and RUN (tools/c64term.py load nmiack.prg --run --exit 60). Result at $D7FF: $00 pass, $FF fail.
;   $C000/$C001 flags left (lo/hi), $C002/$C003 rounds with more than two NMIs, $C004 last bad D, $C005 its handler
;   $C006 = $A5 done, $C008/$C009 rounds with two NMIs; $C100+D flags left at this D, $C200+D more than two

RES   = $C000
HLEFT = $C100
HMORE = $C200
.ifndef REPS
REPS  = 40
.endif
FIRST = 8
LAST  = 72

cnt   = $FB
savea = $FC
d     = $FD
hn    = $FE
reps  = $02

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
        sta $DD0E
        sta $DD0F
        tax
:       sta RES,x
        sta HLEFT,x
        sta HMORE,x
        inx
        bne :-
        lda #$35                 ; RAM under the KERNAL: our own NMI vector
        sta $01
        lda #$83                 ; CIA 2: NMIs from both timers
        sta $DD0D
        lda #REPS
        sta reps
again:  ldx #4
        stx hn
nexth:  ldx hn
        lda vlo,x
        sta $FFFA
        lda vhi,x
        sta $FFFB
        lda #FIRST
        sta d
nextd:  lda #0
        sta cnt
        sta $DD05
        sta $DD07
        lda #40                  ; A: 40 cycles from its start; B started 6 cycles later
        sta $DD04
        clc
        adc d
        sec
        sbc #6
        sta $DD06
        lda #$19                 ; force load, one shot, start
        sta $DD0E
        nop
        sta $DD0F
        ldx #40
:       dex
        bne :-
:       lda $DD0E                ; both timers done (in turbo the loop above is over long before them), and time
        ora $DD0F                ; for their handlers: bus reads, 1us each at any speed
        lsr
        bcs :-
        ldx #16
:       bit $D012
        dex
        bne :-
        lda $DD0D                ; a flag still here: its NMI never came
        and #$03
        beq :+
        ldx d
        inc HLEFT,x
        inc RES
        bne bad
        inc RES+1
bad:    stx RES+4
        lda hn
        sta RES+5
:       lda cnt
        cmp #2
        bcc ok
        bne more
        inc RES+8
        bne ok
        inc RES+9
        bne ok
more:   ldx d
        inc HMORE,x
        inc RES+2
        bne ok
        inc RES+3
ok:     inc d
        lda d
        cmp #LAST
        beq :+
        jmp nextd
:       dec hn
        bmi :+
        jmp nexth
:       dec reps
        beq :+
        jmp again
:

        lda #$7F
        sta $DD0D
        lda $DD0D
        lda #$37
        sta $01
        lda #$A5
        sta RES+6
        lda #$81                 ; the KERNAL's timer IRQ again
        sta $DC0D
        ldy #0
        lda RES
        ora RES+1
        ora RES+2
        ora RES+3
        beq :+
        dey
:       sty $D7FF
        cli
        rts

h0:     sta savea                ; Turbo Outrun's
        inc cnt
        lda $DD0D
        lda savea
        rti
h1:     inc cnt
        bit $DD0D
        rti
h2:     inc cnt
        bit $DD0D
        nop
        rti
h3:     inc cnt
        bit $DD0D
        inc dummy
        rti
h4:     bit $DD0D                ; the acknowledge first of all
        inc cnt
        rti
dummy:  .byte 0
vlo:    .byte <h0, <h1, <h2, <h3, <h4
vhi:    .byte >h0, >h1, >h2, >h3, >h4
