; SPDX-License-Identifier: GPL-3.0-or-later
; miditest.s - a C64 MIDI interface, as a program sees it: finds it at the addresses programs use, then checks
;   TX    a third byte has to wait for the first: 320us (315 cycles)
;   6840  (Passport) timer 1, latch 9999: 100 time outs in 1,000,000 cycles, against CIA2's timers (a PAL C64)
;   LOOP  63 bytes (21 notes) sent and received by interrupt: only with TX and RX connected (the UART header's two pins bridged,
;         nothing else on it; or a MIDI cable from OUT to IN)
;
; The board: !midi NAME, !save, then load and RUN. VICE: x64sc -midi -miditype 0-4 (no 6840 there, no loop).
; VICE 3.10: $01 for 0, 2, 3 and 4 (TX 293 cycles); $FF for 1 (6840) and with no interface.
; Result at $D7FF: $00 pass, $01 pass but nothing came back (no loop), $FF fail.
;   $C000 the interface: 0 none, 1 Sequential / Namesoft, 2 Passport, 3 Datel, 4 Maplin; $C001/2 TX cycles
;   $C003 IRQs, $C004 NMIs, $C005 bytes received, $C006 wrong ones; $C007-9 6840: cycles for 100 (24 bit)
;   $C00A what failed: 1 none found, 2 TX, 4 6840, 8 LOOP; $C0FF $A5 when done. The display is off while it runs.

RES   = $C000
BUF   = $C100
OUT   = $C200
CHROUT = $FFD2
PTM   = $DE00
N     = 63

        .export __LOADADDR__ : absolute = 1
        .segment "LOADADDR"
        .word $0801
        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0
basic_end:
        .word 0

        .segment "CODE"
start:  ldx #0
        txa
:       sta RES,x
        sta BUF,x
        inx
        bne :-
        lda #$0B
        sta $D011
        lda $0314
        sta oldirq
        lda $0315
        sta oldirq+1
        lda $0318
        sta oldnmi
        lda $0319
        sta oldnmi+1

        ; ---- find it ----
        ldx #0
find:   jsr patch
        inx
        stx RES
        lda #3
        jsr wctrl
        lda mode
        jsr wctrl
        jsr rstat
        and #$83
        cmp #$02                 ; ready to send, nothing received
        bne next
        lda #$FE                 ; (active sensing: does nothing to a synth)
        jsr wtx
        jsr wtx
        jsr rstat
        and #$02
        bne next                 ; two bytes in: full
        jsr ms2
        jsr rstat
        and #$02
        bne found
next:   ldx RES
        cpx #4
        bne find
        lda #0
        sta RES
        lda #1
        sta RES+10
        jmp report

        ; ---- TX: the time until the second byte is in the shifter ----
found:  jsr ms2
        jsr ms2
        sei
        lda #$FF
        sta $DD04
        sta $DD05
        lda #0
        sta $DD0F
        lda #$FE
        jsr wtx                  ; into the shifter
        ldx #%00011001           ; load, one shot, start
        stx $DD0E
        jsr wtx                  ; waits
:       jsr rstat
        and #$02
        beq :-
        lda #0
        sta $DD0E
        cli
        sec
        lda #$FF
        sbc $DD04
        sta RES+1
        lda #$FF
        sbc $DD05
        sta RES+2
        cmp #1                   ; 256..351, or 240..255
        beq txhi
        bcs txbad
        lda RES+1
        cmp #240
        bcs txok
        bcc txbad
txhi:   lda RES+1
        cmp #96
        bcc txok
txbad:  lda #2
        jsr failed
txok:   lda RES
        cmp #2
        bne :+
        jsr ptm

        ; ---- LOOP ----
:       jsr ms2
        jsr ms2
        ldx #0                   ; $90, 1, 2, $90, 4, 5...: real messages, for a USB port (it has no others)
note:   ldy #2
        lda #$90
:       sta OUT,x
        inx
        txa
        dey
        bpl :-
        cpx #N
        bne note
        lda #3                   ; drop what came back until now
        jsr wctrl
        sei
        lda #<irq
        sta $0314
        lda #>irq
        sta $0315
        lda #<nmi
        sta $0318
        lda #>nmi
        sta $0319
        cli
        lda mode
        ora #$80
        jsr wctrl
        ldy #0
send:   jsr rstat
        and #$02
        beq send
        lda OUT,y
        jsr wtx
        iny
        cpy #N
        bne send
        ldy #10
:       jsr ms2
        dey
        bne :-
        lda #3
        jsr wctrl
        sei
        lda oldirq
        sta $0314
        lda oldirq+1
        sta $0315
        lda oldnmi
        sta $0318
        lda oldnmi+1
        sta $0319
        cli
        lda RES+5
        beq report               ; no loop
        ldx #0
        ldy #0
:       lda OUT,x
        cmp BUF,x
        beq :+
        iny
:       inx
        cpx #N
        bne :--
        sty RES+6
        tya
        bne lpbad
        lda RES+5
        cmp #N
        bne lpbad
        clc
        lda RES+3                ; one interrupt a byte, all of one kind
        adc RES+4
        cmp #N
        bne lpbad
        lda RES+3
        beq report
        lda RES+4
        beq report
lpbad:  lda #8
        jsr failed

        ; ---- report ----
report: lda #$1B
        sta $D011
        lda RES
        asl
        tax
        lda names,x
        ldy names+1,x
        jsr print
        lda #<ttx
        ldy #>ttx
        jsr print
        lda RES+2
        jsr hex
        lda RES+1
        jsr hex
        lda #<tptm
        ldy #>tptm
        jsr print
        lda RES+9
        jsr hex
        lda RES+8
        jsr hex
        lda RES+7
        jsr hex
        lda #<tirq
        ldy #>tirq
        jsr print
        lda RES+3
        jsr hex
        lda #<tnmi
        ldy #>tnmi
        jsr print
        lda RES+4
        jsr hex
        lda #<tbad
        ldy #>tbad
        jsr print
        lda RES+6
        jsr hex
        lda #$A5
        sta RES+$FF
        lda RES+10
        bne isbad
        lda RES+5
        bne good
        lda #<tnoloop
        ldy #>tnoloop
        jsr print
        lda #1
        bne exit
good:   lda #<tpass
        ldy #>tpass
        jsr print
        lda #0
        beq exit
isbad:  lda #<tfail
        ldy #>tfail
        jsr print
        lda RES+10
        jsr hex
        lda #$0D
        jsr CHROUT
        lda #$FF
exit:   sta $D7FF
        rts

failed: ora RES+10
        sta RES+10
        rts

        ; ---- the 6840 ----
ptm:    lda #1
        sta PTM+1                ; $DE00 is timer 1's control
        sta PTM                  ; hold all
        lda #>9999
        sta PTM+2
        lda #<9999
        sta PTM+3
        lda PTM+2                ; held: the counter reads as its latch
        ldx PTM+3
        cmp #>9999
        bne ptmbad
        cpx #<9999
        bne ptmbad
        sei
        lda #$FF
        sta $DD04
        sta $DD05
        sta $DD06
        sta $DD07
        lda #%01010001           ; timer B counts timer A
        sta $DD0F
        lda #%00010001
        ldx #2                   ; the C64's clock, no interrupt
        sta $DD0E
        stx PTM
        ldy #100
pwait:  lda PTM+1
        and #1
        beq pwait
        lda PTM+2                ; acknowledged
        lda PTM+3
        dey
        bne pwait
        lda #0
        sta $DD0E
        sta $DD0F
        cli
        lda #1
        sta PTM
        sec
        lda #$FF
        sbc $DD04
        sta RES+7
        lda #$FF
        sbc $DD05
        sta RES+8
        lda #$FF
        sbc $DD06
        sta RES+9
        cmp #$0F                 ; 1,000,000 = $0F4240: $0F41xx-$0F43xx
        bne ptmbad
        lda RES+8
        cmp #$41
        bcc ptmbad
        cmp #$44
        bcs ptmbad
        rts
ptmbad: cli
        lda #4
        jmp failed

        ; ---- interrupts ----
irq:    jsr rstat
        bmi :+
        jmp (oldirq)
:       inc RES+3
        jsr take
        jmp $EA81
nmi:    pha
        txa
        pha
        tya
        pha
        jsr rstat
        bpl :+
        inc RES+4
        jsr take
:       pla
        tay
        pla
        tax
        pla
        rti
take:   jsr rrx
        ldx RES+5
        sta BUF,x
        inc RES+5
        rts

        ; ---- the interface's registers: the addresses are patched in ----
patch:  txa
        pha
        asl
        asl
        tay
        lda regs,y
        sta wctrl+1
        lda regs+1,y
        sta rstat+1
        lda regs+2,y
        sta wtx+1
        lda regs+3,y
        sta rrx+1
        lda pages,x
        sta wctrl+2
        sta rstat+2
        sta wtx+2
        sta rrx+2
        lda modes,x
        sta mode
        pla
        tax
        rts
wctrl:  sta $DE00
        rts
rstat:  lda $DE00
        rts
wtx:    sta $DE00
        rts
rrx:    lda $DE00
        rts

ms2:    pha                      ; 2ms, by CIA1's timer B: the same in turbo
        lda #<1970
        sta $DC06
        lda #>1970
        sta $DC07
        lda #%00011001           ; load, one shot, start
        sta $DC0F
:       lda $DC0F                ; it stops itself
        lsr
        bcs :-
        pla
        rts

print:  sta $FB
        sty $FC
        ldy #0
:       lda ($FB),y
        beq :+
        jsr CHROUT
        iny
        bne :-
:       rts
hex:    pha
        lsr
        lsr
        lsr
        lsr
        jsr :+
        pla
        and #15
:       tax
        lda digits,x
        jmp CHROUT

regs:   .byte 0,2,1,3, 8,8,9,9, 4,6,5,7, 0,0,1,1
pages:  .byte $DE,$DE,$DE,$DF
modes:  .byte $15,$15,$16,$16
names:  .word nnone, nseq, npass, ndatel, nmap
nnone:  .byte $0D, "NO MIDI INTERFACE", 0
nseq:   .byte $0D, "SEQUENTIAL (NAMESOFT: NMI)", 0
npass:  .byte $0D, "PASSPORT", 0
ndatel: .byte $0D, "DATEL", 0
nmap:   .byte $0D, "MAPLIN", 0
ttx:    .byte $0D, "TX CYCLES $", 0
tptm:   .byte $0D, "6840 $", 0
tirq:   .byte $0D, "IRQS $", 0
tnmi:   .byte "  NMIS $", 0
tbad:   .byte "  WRONG $", 0
tpass:  .byte $0D, "PASS", $0D, 0
tnoloop: .byte $0D, "PASS, BUT NOTHING CAME BACK (NO LOOP)", $0D, 0
tfail:  .byte $0D, "FAIL ", 0
digits: .byte "0123456789ABCDEF"
mode:   .byte 0
oldirq: .word 0
oldnmi: .word 0
