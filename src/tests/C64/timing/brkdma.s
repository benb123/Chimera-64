; SPDX-License-Identifier: GPL-3.0-or-later
; brkdma.s - a BRK's three stack pushes against sprite 0's DMA, cycle by cycle. The question (tools/pio_feed_sim.py
; --late-ba): if sprite 0's BA fell only in PHI2 of cycle 55 on its first DMA line, the board's BA monitor, which
; looks in PHI1, would count the 3 notice cycles from 56 and let a write through in cycle 58, when the VIC has the
; bus. It doesn't: the board, the real 6510 (passive mode) and VICE give the same table, with the notice in 55-57 on
; the first DMA line as on the second.
;
; A double raster IRQ syncs to the cycle on line LINE-2 (no sprite DMA there) and waits a line; then a delay of
; d = 0..NSW-1 cycles (a CMP chain) and a BRK, its three stack bytes marked $EE first: a push that never reaches RAM
; leaves $EE. For each d: the BRK's time (CIA 2 timer B, from a fixed point before the delay to the handler's first
; read) and the three bytes it pushed. Cases: 0 sprite 0's first DMA line is LINE, 1 its second line is LINE, 2 no
; sprite. Screen off (no badlines). Each d runs REP times: the runs must agree (the sync is exact).
;
; At 1MHz with 80 columns off (!w80 boot off), on the 6510 and on the 65816 (emulation mode: the same table; it lost
; cycles at every BRK, all 96 entries wrong, until w65cyc.h ran BRK itself).
; Load and RUN (tools/c64term.py load brkdma.prg --run --exit 30). Result at $D7FF: $00 pass, $FF fail.
;   $C000 how many entries differ from WANT; $C001 runs that disagreed; $C0FF = $A5 done
;   $C100+32c+d time - d, $C200 P pushed, $C300 PCL, $C400 PCH, $C500 1 = the REP runs disagreed

RES    = $C000
NSW    = 32
REP    = 3
NCASE  = 3
LINE   = $80
SPRBLK = 13
.ifndef DLY
DLY    = 4                       ; the sync: DLY x 5 + FINE cycles before the CMP $D012 at the line's change
.endif
.ifndef FINE
FINE   = 6
.endif

t0     = $F8
t1     = $F9
done   = $FA
dly    = $FB
case   = $FC
rep    = $FD
idx    = $FE
delta  = $03                     ; (not $F0-$F3: the KERNAL's screen line table)
sp_p   = $04
sp_pcl = $05
sp_pch = $06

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
        sta $D010
        sta $D01B
        lda #$0B                 ; screen off (no badlines), line bit 8 clear
        sta $D011
        lda #$35                 ; KERNAL out: our own IRQ vector at $FFFE
        sta $01
        ldx #0
        txa
:       sta RES,x
        sta RES+$100,x
        sta RES+$200,x
        sta RES+$300,x
        sta RES+$400,x
        sta RES+$500,x
        inx
        bne :-
        lda #SPRBLK
        sta $07F8
        lda $EA                  ; the delay chain's CMP $EA: a set value, for the flags the BRK pushes ($34)
        sta keepea               ; (it is in the KERNAL's screen line table: put back at the end)
        lda #$84
        sta $EA
        lda #$A0
        sta $D000
        lda #$FF                 ; CIA 2 timer B: free running, one count per cycle
        sta $DD06
        sta $DD07
        lda #$11
        sta $DD0F
        lda #<nmi
        sta $FFFA
        lda #>nmi
        sta $FFFB

        ldx #0
cloop:  stx case
        lda #0
        sta dly
dloop:  lda #0
        sta rep
rloop:  ldx case
        lda spry,x
        sta $D001
        lda spren,x
        sta $D015
        lda #<irq1
        sta $FFFE
        lda #>irq1
        sta $FFFF
        lda #LINE-3
        sta $D012
        lda #$0F
        sta $D019
        lda #1
        sta $D01A
        lda #<chainc5            ; the delay: enter the chain d bytes before its end
        sec
        sbc dly
        sta jmpd+1
        lda #>chainc5
        sbc #0
        sta jmpd+2
        lda #0
        sta done
        cli
:       lda done
        beq :-
        sei

        lda case                 ; idx = 32 case + d
        asl
        asl
        asl
        asl
        asl
        ora dly
        tay
        lda delta
        sec
        sbc dly
        sta delta
        lda rep
        bne cmprep
        lda delta
        sta RES+$100,y
        lda sp_p
        sta RES+$200,y
        lda sp_pcl
        sta RES+$300,y
        lda sp_pch
        sta RES+$400,y
        jmp rnext
cmprep: lda delta
        cmp RES+$100,y
        bne repbad
        lda sp_p
        cmp RES+$200,y
        bne repbad
        lda sp_pcl
        cmp RES+$300,y
        bne repbad
        lda sp_pch
        cmp RES+$400,y
        beq rnext
repbad: lda #1
        sta RES+$500,y
rnext:  inc rep
        lda rep
        cmp #REP
        beq :+
        jmp rloop
:
        inc dly
        lda dly
        cmp #NSW
        beq :+
        jmp dloop
:       ldx case
        inx
        cpx #NCASE
        beq :+
        jmp cloop

:       lda keepea               ; back to BASIC
        sta $EA
        lda #0
        sta $D01A
        sta $D015
        lda #$37
        sta $01
        lda #$1B
        sta $D011
        lda #$81
        sta $DC0D

        ldy #0                   ; check
        ldx #0
chk:    lda RES+$500,y
        beq :+
        inc RES+1
:
        lda RES+$100,y
        cmp want,y
        beq :+
        inx
:       lda RES+$200,y           ; the pushes: P, PCL, PCH ($EE: one never reached RAM)
        cmp #$34
        beq :+
        inx
:       lda RES+$300,y
        cmp #<(brkop+2)
        beq :+
        inx
:       lda RES+$400,y
        cmp #>(brkop+2)
        beq :+
        inx
:
        iny
        cpy #NCASE*32
        bne chk
        stx RES
        txa
        ora RES+1
        beq :+
        lda #$FF
:       sta $D7FF
        lda #$A5
        sta RES+$FF
        cli
        rts

        .res 16                  ; keeps the timed loops below off a page boundary (a taken branch across it: +1 cycle)

irq1:   lda #<irq2
        sta $FFFE
        lda #>irq2
        sta $FFFF
        inc $D012
        lda #1
        sta $D019
        tsx
        cli
        .res 34, $EA             ; NOPs: the second IRQ comes in one of these (0 or 1 cycle late)

irq2:   txs                      ; back on irq1's stack frame
        lda #<brkh
        sta $FFFE
        lda #>brkh
        sta $FFFF
        lda #1
        sta $D019
        ldx #DLY
syncl:  dex
        bne syncl
        .assert >syncl = >*, error, "the sync loop crosses a page"
.if FINE = 2 || FINE = 5 || FINE = 7
        nop
.endif
.if FINE = 3 || FINE = 5 || FINE = 6 || FINE = 7
        bit $EA
.endif
.if FINE = 4 || FINE = 6 || FINE = 7
        nop
        nop
.endif
        lda #LINE-2              ; read at the line's change: one cycle more when still LINE-1
        cmp $D012
        beq :+
:       tsx                      ; mark where the BRK will push
        lda #$EE
        sta a:$0100,x
        sta a:$00FF,x
        sta a:$00FE,x
        lda $DD06
        sta t0
        ldx #12                  ; a line (63 cycles): sprite 0's DMA in LINE-1 (case 1) stalls here, not in the sync
linel:  dex
        bne linel
        .assert >linel = >*, error, "the line loop crosses a page"
        nop
        lda #0                   ; the CMPs' flags (pushed in P: $34) the same every run
jmpd:   jmp chainc5
        .res NSW, $C9            ; CMP #$C9 ...: entered d bytes before chainc5, a delay of d + 3 cycles
chainc5:.byte $C5, $EA
brkop:  brk
        .byte 0

brkh:   lda $DD06
        sta t1
        tsx
        lda $0101,x
        sta sp_p
        lda $0102,x
        sta sp_pcl
        lda $0103,x
        sta sp_pch
        txa                      ; drop the BRK's frame: back on irq1's
        clc
        adc #3
        tax
        txs
        lda t0
        sec
        sbc t1
        sta delta
        lda #0
        sta $D01A
        lda #1
        sta $D019
        sta done
nmi:    rti

keepea: .byte 0
spry:   .byte LINE, LINE-1, LINE
spren:  .byte 1, 1, 0
; VICE x64sc 3.10 (the board and the real 6510 the same): time - d. 85 no stall; 90 the 5 cycle stall of sprite 0's
; DMA (55-59); 89/88/87 one/two/three pushes in its notice cycles (55-57). Case 1: +5 for sprite 0's DMA in LINE-1.
want:
        .byte $55, $55, $55, $55, $55, $55, $55, $5A, $5A, $5A, $5A, $5A, $5A, $59, $58, $57  ; case 0
        .byte $5A, $5A, $5A, $5A, $5A, $5A, $5A, $5A, $5A, $5A, $5A, $5A, $5A, $5A, $5A, $5A
        .byte $5A, $5A, $5F, $5F, $5F, $5F, $5F, $5F, $5E, $5D, $5C, $5F, $5F, $5F, $5F, $5F  ; case 1
        .byte $5F, $5F, $5F, $5F, $5F, $5F, $5F, $5F, $5F, $5F, $5F, $5F, $5F, $5F, $5F, $5F
        .byte $55, $55, $55, $55, $55, $55, $55, $55, $55, $55, $55, $55, $55, $55, $55, $55  ; case 2
        .byte $55, $55, $55, $55, $55, $55, $55, $55, $55, $55, $55, $55, $55, $55, $55, $55
