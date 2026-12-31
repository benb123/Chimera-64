; SPDX-License-Identifier: GPL-3.0-or-later
; gngload.s - Ghosts'n Goblins' fast loader byte receive at 1MHz: the cycles between its $DD00 handshake write and
; its four $DD00 reads (GhostNGoblinsArcade_N0S_FL_Universal.d64, "GHOSTNGOBLIN.D64" on the Pi1541).
;
; The game's receive routine ($5694-$56D4 in VICE, 2026-12-19): BIT $DD00 / BVC (the drive is ready); SEC / LDA $D012 /
; SBC #$2F+YSCROLL / BCC / AND #7 / BEQ (not on the line before a badline); LDA #$23 / STA $DD00 / NOP / AND #$DF /
; STA $DD00 (the handshake: DATA low then released); LDA #$EA; LDA $DD00 / LSR / LSR / EOR $DD00 / LSR / LSR /
; EOR $DD00 / LSR / LSR / EOR $DD00 / EOR #3 (two bits per read, 6, 12, 18 and 24 cycles after the release). The drive
; sends its bits timed from the handshake: one cycle lost or gained in that window and the byte is wrong. (In
; 2026-12 one extra compare in front of $DD00 in emulator.cpp readFromC64() delayed the next bus op and stopped
; JiffyDOS and game loads at 1MHz.)
;
; No drive needed: the drive's ready wait is the BIT $DD00 read alone (no loop: a drive holding CLK can't hang it).
; Here the window (STX $DD0F starting CIA2 timer B, then the game's code from LDA #$23 to its last EOR $DD00, then
; LDY $DD06) is timed:
;    (Turbo: the board runs at 1MHz from a $DD00 write that changes a serial line until 50ms without a $DD00 access,
;    superCPU.hpp; the handshake's first write is the one that switches it. So with the CPU in turbo the window
;    starts in turbo: STX $DD0F to STA $DD00 is 6 cycles at 1MHz, 1-2 bus cycles in turbo.)
; 0. speed: 24 NOPs timed (1MHz: 48 cycles; turbo: a few): $C00E = 1 if in turbo.
; 1. screen off (no badlines): a first byte (from turbo if the CPU was in it: $C00D), then 256 bytes, all the same
;    time: the nominal window (VICE: see $C002).
; 2. screen on (YSCROLL 3, badlines), ITERS bytes at every alignment to the raster: the game's $D012 check keeps
;    badlines out of the window, so every window must be nominal too (VICE: all 40000). A longer one is a byte a
;    badline stalled; a shorter one a cycle the CPU didn't take.
; 3. loopback: the C64's own serial lines: DATA OUT on must read DATA IN low on the next read, off reads high; the
;    same for CLK (VICE: $63 / $C3, $93 / $C3). Fails if the drive holds the lines too (switch it on, idle, or unplug).
; 4. gaps: GAPS bytes, each after 8 frames (160ms) with no $DD00 access, as the first byte of a file after the game
;    unpacks the last one: in turbo each starts in turbo. At 1MHz every window must be nominal; in turbo nominal +
;    TLO..THI (the 6 cycles before the handshake take 1-2 bus cycles): any other is a cycle gained or lost around
;    the switch to 1MHz, between the handshake and the reads (GnG froze loading with the 6510 at 20MHz, 2026-12-19).
;
; Load and RUN (tools/c64term.py load gngload.prg --run --exit 30). Result at $D7FF: $00 pass, $FF fail.
;   $C000/$C001 screen-on windows not nominal (lo/hi), $C002 nominal (timer B lo), $C003 screen-off disagreements
;   $C004 $DD00 with DATA OUT on, $C005 off; $C006 with CLK OUT on, $C007 off (bits 6 CLK IN, 7 DATA IN)
;   $C008 fail bits (1 a screen-on window not nominal, 2 screen off not constant, 4 loopback, 8 a gap's window),
;   $C009 the byte received
;   $C00A/$C00B bytes run (lo/hi), $C00C reads with CLK IN low (the drive not ready: count, saturating), $C00D the
;   first byte's window, $C00E 1 = turbo, $C00F = $A5; $C010 the speed check's timer B lo (1MHz: VICE value)
;   $C300+n gap byte n's window (timer B lo)
;   $C100+t / $C200+t screen-on windows with timer B lo = t (lo / hi count)

RES   = $C000
HLO   = $C100
HHI   = $C200
GAPR  = $C300
.ifndef ITERS
ITERS = 40000
.endif
.ifndef GAPS
GAPS = 64
.endif
TLO = 4                     ; in turbo a gap's window reads nominal + TLO..THI (timer B counts down: shorter)
THI = 5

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
        sta HLO,x
        sta HHI,x
        inx
        bne :-
        lda $DD00
        sta savdd
        lda #$FF
        sta $DD06
        sta $DD07
        ldx #$19                 ; X: CIA2 CRB force load + start (one-shot)

; 0. speed
        stx $DD0F
        .repeat 24
        nop
        .endrepeat
        ldy $DD06
        sty RES+16
        lda #0
        cpy #$FF-30              ; 1MHz: 48 cycles and more
        bcc :+
        lda #1
:       sta RES+14

; 1. screen off: the nominal window
        lda #$0B
        sta $D011
        jsr recv                 ; the first byte: from turbo, if in turbo
        sty RES+13
        jsr recv
        sty RES+2
        sta RES+9
        lda #0
        sta cnt
off:    jsr recv
        cpy RES+2
        beq :+
        inc RES+3
        bne :+
        dec RES+3
:       dec cnt
        bne off

; 3. loopback (screen still off)
        lda #$23                 ; DATA OUT on (bank bits 3)
        sta $DD00
        lda $DD00
        sta RES+4
        lda #$03
        sta $DD00
        lda $DD00
        sta RES+5
        lda #$13                 ; CLK OUT on
        sta $DD00
        lda $DD00
        sta RES+6
        lda #$03
        sta $DD00
        lda $DD00
        sta RES+7

; 2. screen on: every alignment
        lda #$1B
        sta $D011
        lda #0
        sta cntl
        sta cnth
on:     jsr recv
        tya
        tax
        inc HLO,x
        bne :+
        inc HHI,x
:       ldx #$19
        cpy RES+2
        beq :+
        inc RES
        bne :+
        inc RES+1
:       inc cntl
        bne :+
        inc cnth
:       lda cnth
        cmp #>ITERS
        bne on
        lda cntl
        cmp #<ITERS
        bne on
        lda cntl
        sta RES+10
        lda cnth
        sta RES+11

; 4. gaps
        lda #0
        sta cnt
gap:    jsr wait8
        jsr recv
        tya
        ldy cnt
        sta GAPR,y
        inc cnt
        lda cnt
        cmp #GAPS
        bne gap

; verdict
        lda #0                   ; every window nominal (VICE: all 40000)
        sta fail
        lda RES
        ora RES+1
        beq :+
        inc fail
:
        lda RES+3
        beq :+
        lda fail
        ora #2
        sta fail
:       ldy #0                   ; gaps: nominal at 1MHz, nominal + TLO..THI in turbo
gchk:   lda GAPR,y
        sec
        sbc RES+2
        ldx RES+14
        bne gturbo
        cmp #0
        bne gbad
        beq gnext
gturbo: cmp #TLO
        bcc gbad
        cmp #THI+1
        bcc gnext
gbad:   lda fail
        ora #8
        sta fail
gnext:  iny
        cpy #GAPS
        bne gchk
       lda RES+4                ; DATA OUT on: DATA IN (bit 7) low; off: high. CLK: bit 6.
        and #$80
        bne lbad
        lda RES+5
        and #$80
        beq lbad
        lda RES+6
        and #$40
        bne lbad
        lda RES+7
        and #$40
        bne :+
lbad:   lda fail
        ora #4
        sta fail
:       lda fail
        sta RES+8
        beq :+
        lda #$FF
:       sta $D7FF
        lda #$A5
        sta RES+15
        lda savdd
        sta $DD00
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

; The game's byte receive, its timing kept: returns the byte in A, the window's timer B lo in Y.
recv:   bit $DD00                ; the game: BIT $DD00 / BVC back until the drive is ready
        bvs chk
        inc RES+12
        bne chk
        dec RES+12
chk:    sec
        lda $D012
        sbc #$2F+3               ; the game patches in $2F + YSCROLL ($D011 & 7)
        bcc ok
        and #$07
        beq chk
ok:     stx $DD0F                ; (the test) timer B from $FFFF
        lda #$23                 ; the game patches in ($DD00 & 3) | $20
        sta $DD00
        nop
        and #$DF
        sta $DD00
        lda #$EA
        lda $DD00
        lsr
        lsr
        eor $DD00
        lsr
        lsr
        eor $DD00
        lsr
        lsr
        eor $DD00
        ldy $DD06                ; (the test)
        eor #$03
        sta $0500                ; the game: STA $0500,Y
        dec $D020
        inc $D020
        rts

; 8 frames, no $DD00 access (the board's 1MHz for disk access ends after 50ms, checked every ~66ms)
wait8:  lda #8
        sta wf
wfr:
:       bit $D011                ; line 256 and up
        bpl :-
:       bit $D011                ; back to the top
        bmi :-
        dec wf
        bne wfr
        rts

savdd:  .byte 0
wf:     .byte 0
cnt:    .byte 0
cntl:   .byte 0
cnth:   .byte 0
fail:   .byte 0
