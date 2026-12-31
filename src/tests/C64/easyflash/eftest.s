; SPDX-License-Identifier: GPL-3.0-or-later
; eftest.s - a self-checking EasyFlash cartridge: EasyFlash, the 80 columns and the copper API (v2) together.
;
; Build: ./build.sh (ca65/ld65, then mkcrt.py: eftest.crt, 8 banks). Put it in the ROM library (rom-library.py,
; type CRT), choose it in the options menu with 80 COLUMNS on, and boot. It runs once (~20s at 1MHz), prints each
; check on the 80 column screen, then switches itself off and ends at BASIC's READY.
;
; Results at $0340 (tools/c64test.py-style checks read them with !mem): +0 'E' when done, +1 0 all passed (else 1),
; +2.. each check's error count, low byte first: VDC, BANKS, SWITCH, EF RAM, MODES, COPPER.
;
; Checks:
;   VDC     the 80 columns' VDC: R18/R19 set an address ($0FF0, unused), R31 writes two bytes and reads them back.
;   BANKS   banks 1-7, both chips, every byte against mkcrt.py's pattern: (lo*7 + page*13 + bank*31 + chip*101)
;           & 255. 7 banks for the board's 3 cached ones: each bank is copied in.
;   SWITCH  512 switches to a random bank 1-7, each checked at every page's first byte (both chips).
;   EF RAM  $DF00-$DFFF written, 64 switches, read back.
;   MODES   $DE02: off ($04: RAM at $8000, BASIC at $A000), 8K ($06: ROML, BASIC), 16K ($07: ROML, ROMH).
;   COPPER  unlock, version 2; three entries writing RAM (line 100 $0350=$11, line 120 $0351 masked $0F <- $05,
;           line 200 $0350=$22), checked in 50 frames from the raster (cleared after each look, so every
;           frame's write must happen) while banks 1-3 switch; the list read back; a value edited; an entry
;           removed; the queue held then let go; cleared. No edit refused. Only banks 1-3: the board's 3
;           cached ones. A switch to a bank not cached is a copy (~1ms) and may cost that frame's copper
;           writes (README: EasyFlash and the copper).

DE00   = $DE00
DE02   = $DE02
EFRAM  = $DF00
CLADDR = $D6DC                  ; the copper: read address low/high, data, control/status
CLDATA = $D6DE
CLCTRL = $D6DF
VDCA   = $D600
VDCD   = $D601
RES    = $0340
CHROUT = $FFD2
TGT    = $0350                  ; the copper's RAM targets
TGT2   = $0351

        .import __MAIN_LOAD__, __MAIN_RUN__, __MAIN_SIZE__

        .segment "ZEROPAGE"
ptr:    .res 2
exp:    .res 1
pb:     .res 1

        .segment "BSS"
sp:     .res 2                  ; (not zero page: puts uses ptr, saved)
errs:   .res 2
curbank: .res 1
chip:   .res 1
seed:   .res 1
cnt:    .res 2
fcnt:   .res 1
anyfail: .res 1
tnum:   .res 1
lk1:    .res 1                  ; look's values (pb, exp are the bank checks')
lk2:    .res 1
bmask:  .res 1                  ; switch1's banks: 7 (1-7), 3 in the copper's check (1-3)

; ---- bank 0 ROML: the cartridge header and its cold start ----
        .segment "HEADER"
        .word cold, cold
        .byte $C3, $C2, $CD, $38, $30   ; CBM80

        .segment "COLD"
cold:   sei
        jsr $FF84               ; IOINIT
        jsr $FF87               ; RAMTAS
        jsr $FF8A               ; RESTOR
        jsr $FF81               ; CINT (the board's 80 columns come up here)
        cli
        lda #<__MAIN_LOAD__     ; the main program to $C000
        sta ptr
        lda #>__MAIN_LOAD__
        sta ptr+1
        lda #<__MAIN_RUN__
        sta exp
        lda #>__MAIN_RUN__
        sta pb
        ldx #>(__MAIN_SIZE__ + 255)
        ldy #0
@copy:  lda (ptr),y
        sta (exp),y
        iny
        bne @copy
        inc ptr+1
        inc pb
        dex
        bne @copy
        jmp main

; ---- the main program (in RAM at $C000: free to switch banks) ----
        .segment "MAIN"
main:   ldx #$3F
        lda #0
@clr:   sta RES,x
        dex
        bpl @clr
        sta anyfail
        lda #7
        sta bmask
        lda #1
        sta seed
        lda #<s_title
        ldy #>s_title
        jsr puts

        lda #0
        sta tnum
        lda #<s_vdc
        ldy #>s_vdc
        jsr start
        jsr t_vdc
        jsr result

        lda #<s_banks
        ldy #>s_banks
        jsr start
        jsr t_banks
        jsr result

        lda #<s_switch
        ldy #>s_switch
        jsr start
        jsr t_switch
        jsr result

        lda #<s_ram
        ldy #>s_ram
        jsr start
        jsr t_ram
        jsr result

        lda #<s_modes
        ldy #>s_modes
        jsr start
        jsr t_modes
        jsr result

        lda #<s_copper
        ldy #>s_copper
        jsr start
        jsr t_copper
        jsr result

        lda anyfail
        sta RES+1
        bne @bad
        lda #<s_allok
        ldy #>s_allok
        jmp @sum
@bad:   lda #<s_failed
        ldy #>s_failed
@sum:   jsr puts
        lda #'E'
        sta RES
        lda #$04                ; the cartridge off: BASIC at $A000
        sta DE02
        jsr $E453               ; BASIC's vectors
        jsr $E3BF               ; BASIC's RAM
        jmp $E37B               ; BASIC's warm start: READY.

; A check's name printed, its error count cleared.
start:  jsr puts
        lda #0
        sta errs
        sta errs+1
        rts

; The check's count to RES, then OK or FAIL $xxxx.
result: lda tnum
        asl a
        tax
        lda errs
        sta RES+2,x
        lda errs+1
        sta RES+3,x
        inc tnum
        lda errs
        ora errs+1
        bne @f
        lda #<s_ok
        ldy #>s_ok
        jmp puts
@f:     lda #1
        sta anyfail
        lda #<s_fail
        ldy #>s_fail
        jsr puts
        lda errs+1
        jsr hex8
        lda errs
        jsr hex8
        lda #13
        jmp CHROUT

err1:   inc errs                ; (X, Y kept)
        bne @x
        inc errs+1
@x:     rts

puts:   sta sp
        sty sp+1
        lda ptr
        pha
        lda ptr+1
        pha
        lda sp
        sta ptr
        lda sp+1
        sta ptr+1
        ldy #0
@l:     lda (ptr),y
        beq @d
        jsr CHROUT
        iny
        bne @l
@d:     pla
        sta ptr+1
        pla
        sta ptr
        rts

hex8:   pha
        lsr a
        lsr a
        lsr a
        lsr a
        jsr @dig
        pla
        and #$0F
@dig:   cmp #10
        bcc @n
        adc #6                  ; (carry set: + 7)
@n:     adc #'0'
        jmp CHROUT

rnd:    lda seed                ; an 8 bit LFSR
        asl a
        bcc @n
        eor #$1D
@n:     sta seed
        rts

; ---- VDC ----
vw:     stx VDCA
        sta VDCD
        rts
vr:     stx VDCA
        lda VDCD
        rts
t_vdc:  jsr vaddr
        ldx #31
        lda #$5A
        jsr vw
        lda #$A5
        jsr vw
        jsr vaddr
        ldx #31
        jsr vr
        cmp #$5A
        beq @1
        jsr err1
@1:     jsr vr
        cmp #$A5
        beq @2
        jsr err1
@2:     rts
vaddr:  ldx #18
        lda #$0F
        jsr vw
        ldx #19
        lda #$F0
        jmp vw

; ---- banks: every byte ----
; pb = bank * 31 + chip * 101 (mod 256)
base:   lda curbank
        asl a
        asl a
        asl a
        asl a
        asl a
        sec
        sbc curbank
        ldx chip
        beq @c
        clc
        adc #101
@c:     sta pb
        rts

t_banks: lda #1
        sta curbank
@b:     lda curbank
        sta DE00
        lda #0
        sta chip
        lda #$80
        jsr fullchip
        lda #1
        sta chip
        lda #$A0
        jsr fullchip
        inc curbank
        lda curbank
        cmp #8
        bne @b
        rts

fullchip: sta ptr+1
        lda #0
        sta ptr
        jsr base
        ldx #32
@pg:    lda pb
        sta exp
        ldy #0
@by:    lda (ptr),y
        cmp exp
        beq @ok
        jsr err1
@ok:    lda exp
        clc
        adc #7
        sta exp
        iny
        bne @by
        lda pb
        clc
        adc #13
        sta pb
        inc ptr+1
        dex
        bne @pg
        rts

; ---- switches: a random bank, every page's first byte ----
switch1: jsr rnd
        and bmask
        bne @s
        lda bmask
@s:     sta curbank
        sta DE00
        lda #0
        sta chip
        lda #$80
        jsr quickchip
        lda #1
        sta chip
        lda #$A0
        ; (on into quickchip)
quickchip: sta ptr+1
        lda #0
        sta ptr
        jsr base
        ldx #32
        ldy #0
@q:     lda (ptr),y
        cmp pb
        beq @ok
        jsr err1
@ok:    lda pb
        clc
        adc #13
        sta pb
        inc ptr+1
        dex
        bne @q
        rts

t_switch: lda #0
        sta cnt
        lda #2
        sta cnt+1
@l:     jsr switch1
        dec cnt
        bne @l
        dec cnt+1
        bne @l
        rts

; ---- EasyFlash's RAM ----
t_ram:  ldx #0
@w:     txa
        eor #$A5
        sta EFRAM,x
        inx
        bne @w
        lda #64
        sta cnt
@s:     jsr switch1
        dec cnt
        bne @s
        ldx #0
@r:     txa
        eor #$A5
        cmp EFRAM,x
        beq @ok
        jsr err1
@ok:    inx
        bne @r
        rts

; ---- $DE02's modes ----
chk:    beq @ok                 ; Z clear: an error
        jsr err1
@ok:    rts
t_modes: lda #1
        sta DE00
        lda #$3C                ; (16K: the writes go to the RAM below)
        sta $8000
        lda #$C3
        sta $A000
        lda #$04                ; off
        sta DE02
        lda $8000
        cmp #$3C
        jsr chk
        lda $A000
        cmp #$94                ; BASIC's cold start vector, $E394
        jsr chk
        lda #$06                ; 8K
        sta DE02
        lda $8000
        cmp #31                 ; bank 1, ROML, offset 0
        jsr chk
        lda $A000
        cmp #$94
        jsr chk
        lda #$07                ; 16K
        sta DE02
        lda $8000
        cmp #31
        jsr chk
        lda $A000
        cmp #132                ; bank 1, ROMH, offset 0: 31 + 101
        jsr chk
        rts

; ---- the copper ----
; An edit's 8 bytes (A/Y: where) to the queue, once it has room.
send:   sta sp
        sty sp+1
@w:     lda CLCTRL
        and #$10
        bne @w
        lda sp
        sta ptr
        lda sp+1
        sta ptr+1
        ldy #0
@l:     lda (ptr),y
        sta CLDATA
        iny
        cpy #8
        bne @l
        rts

frame1: lda $D011               ; one frame: to line 256, then back below it
        bpl frame1
@b:     lda $D011
        bmi @b
        rts

frames3: jsr frame1
        jsr frame1
        jmp frame1

qwait:  ldx #100                ; the queue empty (made), at most 100 frames
@l:     lda CLCTRL
        and #$40
        beq @ok
        stx cnt
        jsr frame1
        ldx cnt
        dex
        bne @l
        jsr err1
@ok:    rts

; Banks switched until the raster is in lines 150-190 / 250-299.
w150:   jsr switch1
        lda $D011
        bmi w150
        lda $D012
        cmp #150
        bcc w150
        cmp #191
        bcs w150
        rts
w250:   jsr switch1
        lda $D011
        bmi @hi
        lda $D012
        cmp #250
        bcc w250
        rts
@hi:    lda $D012
        cmp #44
        bcs w250
        rts

; N frames (A): line 100's value (X) at 150, 0 cleared there; at 250 what line 200 left (Y).
; Called after frames3 (line 0): TGT cleared first, before line 100. (Not cleared, the last value written before an
; edit took effect stayed for the first check: an edit is made once the beam has passed its entries, so "clear all"
; sent after line 260, the copper's frame start, let line 100 write $44 once more: FAIL $0001, ~1 run in 3.)
look:   sta fcnt
        stx lk1
        sty lk2
        lda #0
        sta TGT
@f:     jsr w150
        lda TGT
        cmp lk1
        jsr chk
        lda #0
        sta TGT
        jsr w250
        lda TGT
        cmp lk2
        jsr chk
        lda #0
        sta TGT
        dec fcnt
        bne @f
        rts

t_copper: lda #$43
        sta CLCTRL
        lda #$48
        sta CLCTRL
        lda CLCTRL
        and #$8F
        cmp #$82                ; unlocked, version 2
        beq @there
        jsr err1
        lda #<s_nocop
        ldy #>s_nocop
        jmp puts
@there: lda #3                  ; banks 1-3 only: cached after their first copy (see below)
        sta bmask
        lda #0                  ; the queue runs
        sta CLCTRL
        lda CLCTRL              ; (status bit 5 cleared)
        lda #<e_clear
        ldy #>e_clear
        jsr send
        lda #$A0
        sta TGT2
        lda #0
        sta TGT
        lda #<e_100
        ldy #>e_100
        jsr send
        lda #<e_120
        ldy #>e_120
        jsr send
        lda #<e_200
        ldy #>e_200
        jsr send
        jsr qwait
        jsr frames3
        ; 50 frames: each write in its frame, while banks switch
        lda #50
        sta fcnt
@f:     jsr w150
        lda TGT
        cmp #$11
        jsr chk
        lda TGT2
        cmp #$A5
        jsr chk
        lda #0
        sta TGT
        lda #$A0
        sta TGT2
        jsr w250
        lda TGT
        cmp #$22
        jsr chk
        lda #0
        sta TGT
        dec fcnt
        bne @f
        ; the list read back
        lda #0
        sta CLADDR
        sta CLADDR+1
        ldx #0
@rb:    lda CLDATA
        cmp rb_want,x
        jsr chk
        inx
        cpx #32
        bne @rb
        ; a value edited: line 100 $33
        lda #<e_100b
        ldy #>e_100b
        jsr send
        jsr qwait
        jsr frames3
        lda #10
        ldx #$33
        ldy #$22
        jsr look
        ; line 200's entry removed
        lda #<e_rm200
        ldy #>e_rm200
        jsr send
        jsr qwait
        jsr frames3
        lda #10
        ldx #$33
        ldy #0
        jsr look
        ; held: line 100 $44 waits in the queue
        lda #1
        sta CLCTRL
        lda #<e_100c
        ldy #>e_100c
        jsr send
        jsr frames3
        lda CLCTRL
        and #$40                ; (queued)
        cmp #$40
        jsr chk
        lda #5
        ldx #$33
        ldy #0
        jsr look
        lda #0                  ; let go
        sta CLCTRL
        jsr qwait
        jsr frames3
        lda #5
        ldx #$44
        ldy #0
        jsr look
        ; cleared
        lda #<e_clear
        ldy #>e_clear
        jsr send
        jsr qwait
        jsr frames3
        lda #5
        ldx #0
        ldy #0
        jsr look
        lda #0
        sta CLADDR
        sta CLADDR+1
        lda CLDATA
        cmp #$FF
        jsr chk
        lda CLDATA
        cmp #$FF
        jsr chk
        lda CLCTRL              ; nothing refused or dropped
        and #$20
        cmp #0
        jsr chk
        rts

; edits: line (2), cycle, address (2), value, mask, op (0 set, 1 remove, 2 clear lines, 3 clear all)
e_clear: .byte 0, 0, 0, 0, 0, 0, 0, 3
e_100:  .byte 100, 0, 10, <TGT, >TGT, $11, $FF, 0
e_120:  .byte 120, 0, 10, <TGT2, >TGT2, $05, $0F, 0
e_200:  .byte 200, 0, 10, <TGT, >TGT, $22, $FF, 0
e_100b: .byte 100, 0, 10, <TGT, >TGT, $33, $FF, 0
e_100c: .byte 100, 0, 10, <TGT, >TGT, $44, $FF, 0
e_rm200: .byte 200, 0, 10, <TGT, >TGT, 0, 0, 1
rb_want: .byte 100, 0, 10, <TGT, >TGT, $11, $FF, 0
        .byte 120, 0, 10, <TGT2, >TGT2, $05, $0F, 0
        .byte 200, 0, 10, <TGT, >TGT, $22, $FF, 0
        .byte $FF, $FF, 0, 0, 0, 0, 0, 0

s_title: .byte 13, "EASYFLASH + 80 COLUMNS + COPPER TEST", 13, 0
s_vdc:  .byte "VDC R31   ", 0
s_banks: .byte "BANKS 1-7 ", 0
s_switch: .byte "SWITCH    ", 0
s_ram:  .byte "EF RAM    ", 0
s_modes: .byte "MODES     ", 0
s_copper: .byte "COPPER    ", 0
s_ok:   .byte "OK", 13, 0
s_fail: .byte "FAIL $", 0
s_nocop: .byte "(NO COPPER V2) ", 0
s_allok: .byte "ALL OK", 13, 0
s_failed: .byte "FAILED", 13, 0

; ---- bank 0 ROMH: the boot stub (in Ultimax at $E000-$FFFF, where the reset vector is) ----
        .segment "STUB"
reset:  sei
        ldx #$FF
        txs
        cld
        ldx #tramp_end - tramp - 1
@l:     lda tramp,x
        sta $0200,x
        dex
        bpl @l
        jmp $0200
tramp:  lda #$07                ; 16K: the KERNAL at $E000 again (this runs from RAM)
        sta DE02
        jmp ($FFFC)             ; its reset: CBM80 at $8004, so on to cold
tramp_end:
nmi:    rti

        .segment "VECTORS"
        .word nmi, reset, nmi
