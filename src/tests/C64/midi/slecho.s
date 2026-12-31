; SPDX-License-Identifier: GPL-3.0-or-later
; slecho.s - sends back everything a SwiftLink receives: bytes in by NMI, out by polling the status register, which
; may take an interrupt away just as a byte comes. For tools/swiftlinktest.py, and VICE's SwiftLink.
;
; Load and RUN. 38400 baud. $D020 changes with each byte that comes. RUN/STOP + RESTORE doesn't end it: reset.

head    = $FB
tail    = $FC
buf     = $C000

        .export __LOADADDR__ : absolute = 1
        .segment "LOADADDR"
        .word $0801
        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0    ; 10 SYS2061
basic_end:
        .word 0

        .segment "CODE"
start:  sei
        lda #$7F
        sta $DC0D
        sta $DD0D
        lda $DD0D
        lda #0
        sta head
        sta tail
        lda #<nmi
        sta $0318
        lda #>nmi
        sta $0319
        sta $DE01               ; reset
        lda #$1F
        sta $DE03
        lda #$09                ; DTR, RTS, interrupts for what comes
        sta $DE02
loop:   ldx tail
        cpx head
        beq loop
:       lda $DE01
        and #$10
        beq :-
        lda buf,x
        sta $DE00
        inc tail
        jmp loop

nmi:    pha
        txa
        pha
        lda $DE01
        and #$08
        beq :+
        lda $DE00
        ldx head
        sta buf,x
        inc head
        inc $D020
:       pla
        tax
        pla
        rti
