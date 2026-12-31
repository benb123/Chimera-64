; SPDX-License-Identifier: GPL-3.0-or-later
; reulat.s - when an REU transfer starts and when the CPU gets the bus back, to the cycle (passive mode's REU
; transfers took 2 cycles more than VICE's: reuspr.s, reuscroll.s on the real 6510).
;
; CIA 2 timer B counts every cycle. A stash (C64 -> REU) with the C64 address fixed on $DD06 (timer B's low byte)
; records the timer in the cycle of each of its reads: so the REU's first read comes how many cycles after the
; STA $DF01's write (start latency), and the CPU's next read of $DD06 how many after the REU's last (end latency).
; A fetch (REU -> C64) of n bytes into RAM: only its total (from the STA's write to the next read of $DD06).
; Screen off (no badlines), sprites off. Each case runs RUNS times: the runs must agree.
;
; VICE (and the board's active modes): the REU's first read in the cycle after the STA's write, the CPU's next
; read straight after the last. Passive mode (the real 6510): one cycle later, all of them (want1). The 6510 is
; held from the right cycle (_DMA LOW in PHI1 of the cycle after the write: ownBuses()), but switching 28 GPIOs
; from the sniffer's PIO to the REU's takes ~0.5us after that, so its first bus op is a cycle late. Before
; 2026-12-19: 3 cycles late, the 6510's next opcode fetch let through first (_DMA a cycle later).
;
; Load and RUN (tools/c64term.py load reulat.prg --run --exit 20). Needs an REU. Result at $D7FF: $00 pass (every
; entry as want, or every one as want1), $FF fail.
;   $C000+8c case c: +1..+4 the stash's reads (stash cases; fetches 0), +7 the CPU's next read of the timer, each
;   in cycles since the timer read before the STA (whose write is 4 cycles after it); $C080 runs that disagreed;
;   $C081 entries not as want, $C082 not as want1; $C0FF = $A5 done; $C100+8c+r run r's first read, $C140+8c+r
;   its end (r = 0..RUNS-1).

RES    = $C000
RUNS   = 4
NCASE  = 4
STASH  = $C300                   ; the stash's bytes come back here (a fetch)
DST    = $C400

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
        lda #$0B                 ; screen off: no badlines (from the next frame: wait for line 0 twice)
        sta $D011
        jsr frame
        jsr frame
        ldx #0
        txa
:       sta RES,x
        sta RES+$100,x
        inx
        bne :-
        lda #$FF                 ; CIA 2 timer B: free running, one count per cycle
        sta $DD06
        sta $DD07
        lda #$11
        sta $DD0F

        ldx #0
cloop:  stx case
        lda #0
        sta run
rloop:  jsr one
        ldx case                 ; RES+8c: the first run's values; later runs compare
        txa
        asl
        asl
        asl
        tay
        ldx #0
:       lda cur,x
        sta tmp
        lda run
        beq first
        lda tmp
        cmp RES,y
        beq next
        inc RES+$80
        jmp next
first:  lda tmp
        sta RES,y
next:   iny
        inx
        cpx #8
        bne :-
        lda case                 ; every run: RES+$100+8c+r the first read, RES+$140+8c+r the end
        asl
        asl
        asl
        ora run
        tay
        lda cur+1
        sta RES+$100,y
        lda cur+7
        sta RES+$140,y
        inc run
        lda run
        cmp #RUNS
        bne rloop
        ldx case
        inx
        cpx #NCASE
        bne cloop

        lda #$1B
        sta $D011
        lda #$81
        sta $DC0D
        ldx #0                   ; check
chk:    lda RES,x
        cmp want,x
        beq :+
        inc RES+$81
:       lda RES,x
        cmp want1,x
        beq :+
        inc RES+$82
:       inx
        cpx #NCASE*8
        bne chk
        lda RES+$81              ; pass: all as want or all as want1, and the runs agree
        beq :+
        lda RES+$82
:       ora RES+$80
        beq :+
        lda #$FF
:       sta $D7FF
        lda #$A5
        sta RES+$FF
        cli
        rts

frame:  lda $D012                 ; wait for line 0
        bne frame
        bit $D011
        bmi frame
:       lda $D012
        beq :-
        rts

; One transfer: case 0 stash 1 byte, 1 stash 4 bytes, 2 fetch 1 byte, 3 fetch 4 bytes.
one:    ldx case
        lda #0
        sta $DF04                ; REU address 0
        sta $DF05
        sta $DF06
        sta $DF08                ; length hi
        lda lens,x
        sta $DF07
        lda stash,x
        beq dofetch
        lda #<$DD06              ; stash: C64 address fixed on timer B's low byte
        sta $DF02
        lda #>$DD06
        sta $DF03
        lda #$80
        sta $DF0A
        lda #$90                 ; execute, stash, $FF00 decode off
        ldx $DD06                ; the timer before
        sta $DF01
        ldy $DD06                ; the timer after
        stx t0
        sty t1
        lda #0                   ; fetch the stashed bytes back into STASH
        sta STASH
        sta STASH+1
        sta STASH+2
        sta STASH+3
        sta $DF0A
        sta $DF04
        lda #<STASH
        sta $DF02
        lda #>STASH
        sta $DF03
        ldx case
        lda lens,x
        sta $DF07
        lda #$91
        sta $DF01
        jmp diffs
dofetch:lda #<DST
        sta $DF02
        lda #>DST
        sta $DF03
        lda #0
        sta $DF0A
        lda #$91                 ; execute, fetch
        ldx $DD06
        sta $DF01
        ldy $DD06
        stx t0
        sty t1
        lda #0
        sta STASH
        sta STASH+1
        sta STASH+2
        sta STASH+3
diffs:  lda t0                   ; cur = t0 - value: cycles since the read before the STA
        sta cur
        ldx #0
:       lda STASH,x
        beq :+
        lda t0
        sec
        sbc STASH,x
:       sta cur+1,x
        inx
        cpx #4
        bne :--
        lda #0
        sta cur+5
        sta cur+6
        lda t0
        sec
        sbc t1
        sta cur+7
        lda #0
        sta cur                  ; (t0 itself varies: keep only the differences)
        rts

case:   .byte 0
run:    .byte 0
tmp:    .byte 0
t0:     .byte 0
t1:     .byte 0
cur:    .res 8
lens:   .byte 1, 4, 1, 4
stash:  .byte 1, 1, 0, 0
; VICE x64sc 3.10: the REU's first read in the cycle after the STA's write (5), one a cycle, and the CPU's next read
; straight after the last (9 for 1 byte, 12 for 4): fetches the same.
want:   .byte 0, 5, 0, 0, 0, 0, 0, 9
        .byte 0, 5, 6, 7, 8, 0, 0, 12
        .byte 0, 0, 0, 0, 0, 0, 0, 9
        .byte 0, 0, 0, 0, 0, 0, 0, 12
; Passive mode (the real 6510, 2026-12-19): one cycle later.
want1:  .byte 0, 6, 0, 0, 0, 0, 0, 10
        .byte 0, 6, 7, 8, 9, 0, 0, 13
        .byte 0, 0, 0, 0, 0, 0, 0, 10
        .byte 0, 0, 0, 0, 0, 0, 0, 13
