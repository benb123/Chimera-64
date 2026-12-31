; SPDX-License-Identifier: GPL-3.0-or-later
; reuscroll.s - Sonic the Hedgehog's REU scroll (Sonic_r5.d81, REU 512KB, 6510 at 1MHz): 25 screen rows and 25 colour
; RAM rows fetched from the REU each frame, the second fetch of each pair relying on autoload.
;
; The game's routine ($1137 in VICE, 2026-12-19): $DF04 = scroll x, length 39 ($DF07/$DF08), then for each row
; X = 24..0: $DF02/$DF03 = the screen row ($C800 + 40 * (24 - X)), $DF05 = the map row (+ page), $DF06 = 1,
; $DF01 = $B1 (execute, autoload, fetch); then only $DF03 = the colour RAM row's high byte ($D8..$DB) and $DF06 = 2,
; $DF01 = $B1 again: C64 address low, REU address low/mid and the length are the ones autoload put back.
; ("Glitching when scrolling" on the board: a byte lost or mistimed while the VIC-II has the bus, a colour RAM
; write that didn't reach the C64, or a register autoload got wrong.)
;
; 1. The REU's banks 1 and 2, pages 0-33, are filled with a pattern (STASH): bank 1 (h, l) = (7h + 3l) ^ $5A,
;    bank 2 = (h + l) & 15.
; 2. Screen off, sprites off: 32 calls, all must take the same time ($C004/$C005, VICE: see below).
; 3. Screen on (badlines), 8 sprites over the rows: FRAMES calls, each started at a different raster line, with a
;    different scroll x (0-255: rows cross REU pages) and map page. After each the 25 screen rows ($C800, read back
;    by the CPU) and 25 colour rows ($D800, read over the bus: the C64's colour RAM) must hold the pattern, and
;    $DF00 must show the end of block. The time each call took is kept for comparing with VICE.
;
; Load and RUN (tools/c64term.py load reuscroll.prg --run --exit 60). Needs an REU (512KB). Result at $D7FF: $00 pass.
;   $C000/$C001 wrong screen bytes, $C002/$C003 wrong colour bytes (lo/hi, saturating), $C004/$C005 the screen-off
;   time (timer B lo/hi: $FFFF - cycles), $C006 screen-off disagreements, $C007 calls without end of block,
;   $C008 fail bits (1 screen, 2 colour, 4 screen-off time not constant or not EXPECT0, 8 end of block, $10 no REU)
;   $C009/$C00A the first wrong byte's address, $C00B its value, $C00C what it should be, $C00F = $A5
;   $C100+n / $C200+n call n's time (timer B lo / hi), $C300+n its start line, $C400+n its scroll x

RES   = $C000
TLO   = $C100
THI   = $C200
TLN   = $C300
TSCRX = $C400
SCR   = $C800
BUF   = $C500                ; 256 bytes for the REU fill
.ifndef FRAMES
FRAMES = 200
.endif
.ifndef EXPECT0
EXPECT0 = $F1C5              ; the screen-off time in VICE ($FFFF - 3642 cycles); 0: not checked
.endif

ZX    = $89                  ; the game's zero page: scroll x (REU address low)
ZPAGE = $8A                  ; map page (added to the row's REU address mid)
ZROW  = $8B                  ; first row index into rowmid
H     = $FB                  ; (verify) pattern row
L     = $FC                  ; (verify) pattern column
PTR   = $FD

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
        sta TLO,x
        sta THI,x
        sta TLN,x
        sta TSCRX,x
        inx
        bne :-
        lda #$FF
        sta $DD06
        sta $DD07

; Is there an REU? ($DF02 reads back what was written)
        lda #$5A
        sta $DF02
        lda #$A5
        sta $DF03
        lda $DF02
        cmp #$5A
        bne noreu
        lda $DF03
        cmp #$A5
        beq reuok
noreu:  lda #$10
        sta RES+8
        jmp verdict
reuok:  lda #0
        sta $DF09                ; no REU interrupts
        sta $DF0A                ; no fixed addresses

; 1. fill banks 1 and 2, pages 0-31
        lda #0
        sta H
fill:   ldx #0                   ; bank 1: (7h + 3l) ^ $5A
:       stx L
        jsr pscr
        sta BUF,x
        inx
        bne :-
        lda #1
        jsr stash
        ldx #0                   ; bank 2: (h + l) & 15
:       stx L
        jsr pcol
        sta BUF,x
        inx
        bne :-
        lda #2
        jsr stash
        inc H
        lda H
        cmp #34                  ; map pages 0-7 + rows 0-24 + one page crossed
        bne fill

; 2. screen off, sprites off
        lda #$0B
        sta $D011
        lda #$F8                 ; blanking takes effect from the next frame (DEN is looked at in line $30)
        sta line
        jsr waitl
        jsr waitl
        lda #0
        sta ZX
        sta ZPAGE
        sta ZROW
        jsr timed
        lda tlo
        sta RES+4
        lda thi
        sta RES+5
        ldy #31
off:    sty cnt
        jsr timed
        lda tlo
        cmp RES+4
        bne :+
        lda thi
        cmp RES+5
        beq :++
:       inc RES+6
:       ldy cnt
        dey
        bpl off

; 3. screen on, sprites on
        ldx #7
:       lda #$FF                 ; sprite data: solid (block 13, $0340)
        sta $0340,x
        sta $0348,x
        sta $0350,x
        sta $0358,x
        sta $0360,x
        sta $0368,x
        sta $0370,x
        sta $0378,x
        lda #13
        sta $07F8,x
        txa
        asl
        tay
        asl
        asl
        asl
        asl
        adc #40
        sta $D000,y
        lda #$70
        sta $D001,y
        dex
        bpl :-
        ldx #$3F
        lda #$FF
:       sta $0340,x
        dex
        bpl :-
        lda #0
        sta $D010
        sta $D017
        sta $D01B
        sta $D01D
        lda #$FF
        sta $D015
        lda #$1B
        sta $D011

        lda #0
        sta frame
on:     lda frame                ; scroll x: 37 * n; map page: n & 7; start line: 23 * n + 16, below 256
        ldx #37
        jsr mul
        sta ZX
        lda frame
        and #7
        sta ZPAGE
        lda frame
        ldx #23
        jsr mul
        clc
        adc #16
        sta line
        jsr waitl
        jsr timed
        ldx frame
        lda tlo
        sta TLO,x
        lda thi
        sta THI,x
        lda line
        sta TLN,x
        lda ZX
        sta TSCRX,x
        lda $DF00                ; end of block
        and #$40
        bne :+
        inc RES+7
:       jsr verify
        inc frame
        lda frame
        cmp #FRAMES
        bne on

verdict:
        lda #0
        sta $D015
        lda #$1B
        sta $D011
        lda RES+8
        ldx RES
        bne :+
        ldx RES+1
        beq :++
:       ora #1
:       ldx RES+2
        bne :+
        ldx RES+3
        beq :++
:       ora #2
:       ldx RES+6
        bne :+
.if EXPECT0
        ldx RES+4
        cpx #<EXPECT0
        bne :+
        ldx RES+5
        cpx #>EXPECT0
        beq :++
.else
        beq :++
.endif
:       ora #4
:       ldx RES+7
        beq :+
        ora #8
:       sta RES+8
        cmp #0
        beq :+
        lda #$FF
:       sta $D7FF
        lda #$A5
        sta RES+15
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

; The call, timed with CIA2 timer B (16 bit, from $FFFF): tlo/thi.
timed:  lda #$19
        sta $DD0F
        jsr scroll
:       lda $DD07
        ldx $DD06
        cmp $DD07
        bne :-
        sta thi
        stx tlo
        rts

; ---- The game's routine ($1137), its tables here ----
scroll: lda ZX
        sta $DF04
        lda #$27
        sta $DF07
        lda #$00
        sta $DF08
        clc
        ldx #$18
        ldy ZROW
srow:   lda rowlo,x
        sta $DF02
        lda rowhi,x
        sta $DF03
        lda rowmid,y
        adc ZPAGE
        sta $DF05
        lda #$01
        sta $DF06
        lda #$B1
        sta $DF01
        lda colhi,x
        sta $DF03
        lda #$02
        sta $DF06
        lda #$B1
        sta $DF01
        iny
        dex
        bpl srow
        rts

; ---- Checks ----
; The 25 rows: screen row k at SCR + 40k holds bank 1 from (page + k, x) on, 39 bytes (on into the next page past
; $FF); colour row k at $D800 + 40k bank 2's, low nybble.
verify: lda #0
        sta krow
vrow:   lda krow                 ; PTR = 40 * k
        ldx #40
        jsr mul16
        lda ZPAGE
        clc
        adc krow
        sta H
        lda ZX
        sta L
        ldy #0
vcol:   lda PTR+1                ; screen
        pha
        clc
        adc #>SCR
        sta PTR+1
        jsr pscr
        cmp (PTR),y
        beq :+
        sta want
        lda (PTR),y
        jsr badscr
:       pla
        sta PTR+1
        pha
        clc
        adc #$D8                 ; colour RAM
        sta PTR+1
        jsr pcol
        sta want
        lda (PTR),y
        and #$0F
        cmp want
        beq :+
        jsr badcol
:       pla
        sta PTR+1
        inc L
        bne :+
        inc H
:       iny
        cpy #39
        bne vcol
        inc krow
        lda krow
        cmp #25
        bne vrow
        rts

badscr: sta RES+11
        lda want
        sta RES+12
        inc RES
        bne :+
        inc RES+1
        bne :+
        dec RES
        dec RES+1
:       jmp first
badcol: sta RES+11
        inc RES+2
        bne :+
        inc RES+3
        bne :+
        dec RES+2
        dec RES+3
:       lda want
        sta RES+12
first:  lda RES+9                ; the first wrong byte's address
        ora RES+10
        bne :+
        tya
        clc
        adc PTR
        sta RES+9
        lda PTR+1
        adc #0
        sta RES+10
:       rts

; The pattern: A = bank 1's byte at (H, L): (7H + 3L) ^ $5A; pcol: (H + L) & 15. X, Y kept.
pscr:   lda H
        asl
        asl
        asl
        sec
        sbc H
        sta tmp
        lda L
        asl
        clc
        adc L
        clc
        adc tmp
        eor #$5A
        rts
pcol:   lda H
        clc
        adc L
        and #$0F
        rts

; STASH BUF to the REU bank A, page H.
stash:  sta $DF06
        lda #<BUF
        sta $DF02
        lda #>BUF
        sta $DF03
        lda #0
        sta $DF04
        sta $DF07
        lda H
        sta $DF05
        lda #1
        sta $DF08
        lda #$90                 ; execute, no autoload, C64 -> REU
        sta $DF01
        rts

; A = (A * X) & $FF
mul:    sta tmp
        lda #0
:       clc
        adc tmp
        dex
        bne :-
        rts
; PTR = A * X (16 bit), X > 0
mul16:  sta tmp
        lda #0
        sta PTR
        sta PTR+1
:       lda PTR
        clc
        adc tmp
        sta PTR
        bcc :+
        inc PTR+1
:       dex
        bne :--
        rts

; Wait for raster line `line` (below 256)
waitl:  lda line
:       cmp $D012
        bne :-
        bit $D011
        bmi :-
        rts

rowlo:  .repeat 25, I
        .byte <(SCR + 40 * (24 - I))
        .endrepeat
rowhi:  .repeat 25, I
        .byte >(SCR + 40 * (24 - I))
        .endrepeat
colhi:  .repeat 25, I
        .byte >($D800 + 40 * (24 - I))
        .endrepeat
rowmid: .repeat 25, I
        .byte I
        .endrepeat

tlo:    .byte 0
thi:    .byte 0
cnt:    .byte 0
frame:  .byte 0
line:   .byte 0
krow:   .byte 0
want:   .byte 0
tmp:    .byte 0
