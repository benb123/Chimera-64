; SPDX-License-Identifier: GPL-3.0-or-later
; t4_copper_readback.s - T4: Copper v2 live list read-back, sorting, wrap, and byte-count reset
;
; Spec (README.md, "Copper: what a program sees", Version 2):
;   - $D6DC (W): read address low byte, resets edit byte count to 0; (R): read address low byte.
;   - $D6DD (W): read address high byte ($00-$07), resets edit byte count to 0; (R): read address high byte.
;   - $D6DE (R): live list byte at read address, then read address + 1.
;   - Live list: sorted by line and cycle, 8 bytes an entry (byte 7 = 0), ending with line $FFFF.
;
; Note: README says read address high byte is $00-$07 (2KB window). We verify wrap from $07FE/$07FF to $0000/$0001.
;
; Board settings: 6510:1 (1MHz), no cart (40 cols OR 80 cols).
; Build:
;   sh src/tests/C64/copper/build.sh
; Run:
;   python3 tools/c64term.py load src/tests/C64/copper/t4_copper_readback.prg --run --exit 30
; Expected time: <2 seconds.
;
; Result at $D7FF: $00 pass, $FF fail.
; Summary at $4100: +0 magic ($A5 done), +1/+2 fail count, +3 log count, +4 overflow, +5 unlock status.
; Failure log at $4200 (8 bytes/record):
;   +0 check_id:
;       1 = unlock/version != $82
;       2 = empty list terminator not $FF,$FF
;       3 = read address register readback mismatch ($D6DC/$D6DD)
;       4 = list entry byte mismatch vs expected sorted table
;       5 = list terminator after 6 entries not $FF,$FF
;       6 = wrap read ($07FE->$0001) byte mismatch or address mismatch
;       7 = writing $D6DC did not reset partial edit byte count
;       8 = writing $D6DD did not reset partial edit byte count
;   +1 sub_id (byte offset or subcase)
;   +2 context
;   +3 expected
;   +4 actual
;   +5 extra0
;   +6 extra1
;   +7 detail

        .include "copper_defs.inc"

TGT_A = TGT_BASE + 0
TGT_B = TGT_BASE + 1
TGT_C = TGT_BASE + 2
TGT_D = TGT_BASE + 3
TGT_E = TGT_BASE + 4
TGT_F = TGT_BASE + 5
TGT_G = TGT_BASE + 6
TGT_H = TGT_BASE + 7

        .segment "EXEHDR"
        .word basic_end
        .word 10
        .byte $9E, "2061", 0     ; 10 SYS2061
basic_end:
        .word 0

        .segment "CODE"
start:
        .assert start = $080D, lderror, "SYS 2061 must enter start"
        sei
        jsr init_common

        jsr cl_unlock
        sta SUM_BASE + 5
        and #$8F
        cmp #$82
        beq @ok
        lda #1
        sta log_id
        lda #0
        sta log_sub
        sta log_ctx
        sta log_ex0
        sta log_ex1
        sta log_det
        lda #$82
        sta log_exp
        lda SUM_BASE + 5
        sta log_act
        jsr log_fail
        jmp done

@ok:
        ; ---- 1. Empty list terminator ----
        jsr cl_clear_all
        jsr cl_wait_idle
        lda #0
        ldy #0
        jsr cl_set_raddr
        ; Verify $D6DC/$D6DD readback == $0000
        lda CLADDRL
        ldy CLADDRH
        jsr check_raddr_zero
        lda CLDATA
        sta zp_t0
        lda CLDATA
        sta zp_t1
        lda zp_t0
        cmp #$FF
        bne @empty_bad
        lda zp_t1
        cmp #$FF
        beq @insert_test
@empty_bad:
        lda #2
        sta log_id
        lda #0
        sta log_sub
        sta log_ctx
        lda #$FF
        sta log_exp
        lda zp_t0
        sta log_act
        lda zp_t1
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail

@insert_test:
        ; ---- 2. Insert 6 known entries OUT OF ORDER ----
        ldx #0
@ins:   ldy #0
@ib:    lda ins_tbl,x
        sta CLDATA
        inx
        iny
        cpy #8
        bne @ib
        cpx #6*8
        bne @ins
        jsr cl_wait_idle

        ; ---- 3. Read back 50 bytes (6*8 + 2) and compare against expected sorted table ----
        lda #0
        ldy #0
        jsr cl_set_raddr
        ldx #0
@rb:    lda CLDATA
        sta LIST_BUF,x
        inx
        cpx #50
        bne @rb

        ; Verify read address advanced to $0032 (50)
        lda CLADDRL
        cmp #50
        bne @ra_bad
        lda CLADDRH
        beq @cmp_entries
@ra_bad:
        lda #3
        sta log_id
        lda #0
        sta log_sub
        sta log_ctx
        lda #50
        sta log_exp
        lda CLADDRL
        sta log_act
        lda CLADDRH
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail

@cmp_entries:
        ldx #0
@ce:    lda LIST_BUF,x
        cmp exp_tbl,x
        beq @cn
        lda #4
        sta log_id
        stx log_sub
        txa
        lsr a
        lsr a
        lsr a
        sta log_ctx             ; entry index
        lda exp_tbl,x
        sta log_exp
        lda LIST_BUF,x
        sta log_act
        lda #0
        sta log_ex0
        sta log_ex1
        sta log_det
        jsr log_fail
        ldx log_sub             ; log_fail uses zp_t0 for the log offset
@cn:    inx
        cpx #48
        bne @ce

        ; Terminator at bytes 48, 49 must be $FF, $FF
        lda LIST_BUF+48
        cmp #$FF
        bne @tbad
        lda LIST_BUF+49
        cmp #$FF
        beq @wrap_test
@tbad:  lda #5
        sta log_id
        lda #48
        sta log_sub
        lda #0
        sta log_ctx
        lda #$FF
        sta log_exp
        lda LIST_BUF+48
        sta log_act
        lda LIST_BUF+49
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail

@wrap_test:
        ; ---- 4. Read address wrap ($07FE -> $07FF -> $0000 -> $0001) ----
        lda #$FE
        ldy #$07
        jsr cl_set_raddr
        lda CLADDRL
        cmp #$FE
        bne @wra_bad
        lda CLADDRH
        cmp #$07
        beq @wrd
@wra_bad:
        lda #3
        sta log_id
        lda #1
        sta log_sub
        lda #0
        sta log_ctx
        lda #$FE
        sta log_exp
        lda CLADDRL
        sta log_act
        lda CLADDRH
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail
@wrd:
        lda CLDATA              ; $07FE
        lda CLDATA              ; $07FF
        lda CLDATA              ; wraps to $0000 -> must equal exp_tbl[0]
        sta LIST_BUF+50
        lda CLDATA              ; wraps to $0001 -> must equal exp_tbl[1]
        sta LIST_BUF+51
        lda CLADDRL
        cmp #$02
        bne @wra2_bad
        lda CLADDRH
        beq @wcmp
@wra2_bad:
        lda #6
        sta log_id
        lda #0
        sta log_sub
        lda #0
        sta log_ctx
        lda #$02
        sta log_exp
        lda CLADDRL
        sta log_act
        lda CLADDRH
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail
@wcmp:  lda LIST_BUF+50
        cmp exp_tbl+0
        bne @wdat_bad
        lda LIST_BUF+51
        cmp exp_tbl+1
        beq @reset_bc_lo
@wdat_bad:
        lda #6
        sta log_id
        lda #1
        sta log_sub
        lda #0
        sta log_ctx
        lda exp_tbl+0
        sta log_exp
        lda LIST_BUF+50
        sta log_act
        lda exp_tbl+1
        sta log_ex0
        lda LIST_BUF+51
        sta log_ex1
        lda #0
        sta log_det
        jsr log_fail

@reset_bc_lo:
        ; ---- 5. Write to $D6DC resets partial edit byte count to 0 ----
        jsr cl_clear_all
        jsr cl_wait_idle
        ; Write 4 garbage bytes to $D6DE
        lda #$AA
        sta CLDATA
        sta CLDATA
        sta CLDATA
        sta CLDATA
        ; Reset edit byte count by writing $D6DC
        lda #0
        sta CLADDRL
        ; Now send valid entry G (line 150, cyc 10, TGT_G, $42, $FF, 0)
        ldx #0
@sg:    lda entry_g,x
        sta CLDATA
        inx
        cpx #8
        bne @sg
        jsr cl_wait_idle
        lda #0
        ldy #0
        jsr cl_set_raddr
        ldx #0
@rg:    lda CLDATA
        sta LIST_BUF,x
        inx
        cpx #10
        bne @rg
        ldx #0
@cg:    lda LIST_BUF,x
        cmp entry_g,x
        bne @cgb
        inx
        cpx #10
        bne @cg
        jmp @reset_bc_hi
@cgb:   lda #7
        sta log_id
        stx log_sub
        lda #0
        sta log_ctx
        lda entry_g,x
        sta log_exp
        lda LIST_BUF,x
        sta log_act
        lda LIST_BUF+8
        sta log_ex0
        lda LIST_BUF+9
        sta log_ex1
        lda #0
        sta log_det
        jsr log_fail

@reset_bc_hi:
        ; ---- 6. Write to $D6DD resets partial edit byte count to 0 ----
        jsr cl_clear_all
        jsr cl_wait_idle
        lda #$55
        sta CLDATA
        sta CLDATA
        sta CLDATA
        ; Reset edit byte count by writing $D6DD
        lda #0
        sta CLADDRH
        ldx #0
@sh:    lda entry_h,x
        sta CLDATA
        inx
        cpx #8
        bne @sh
        jsr cl_wait_idle
        lda #0
        ldy #0
        jsr cl_set_raddr
        ldx #0
@rh:    lda CLDATA
        sta LIST_BUF,x
        inx
        cpx #10
        bne @rh
        ldx #0
@ch:    lda LIST_BUF,x
        cmp entry_h,x
        bne @chb
        inx
        cpx #10
        bne @ch
        jmp done
@chb:   lda #8
        sta log_id
        stx log_sub
        lda #0
        sta log_ctx
        lda entry_h,x
        sta log_exp
        lda LIST_BUF,x
        sta log_act
        lda LIST_BUF+8
        sta log_ex0
        lda LIST_BUF+9
        sta log_ex1
        lda #0
        sta log_det
        jsr log_fail

done:
        jsr cl_clear_all
        jsr cl_wait_idle
        jsr finish_test
        cli
        rts

check_raddr_zero:
        ora #0
        bne @bad
        cpy #0
        beq @ok
@bad:   sta zp_t2
        sty zp_t3
        lda #3
        sta log_id
        lda #2
        sta log_sub
        lda #0
        sta log_ctx
        sta log_exp
        lda zp_t2
        sta log_act
        lda zp_t3
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail
@ok:    rts

; Insertion order (deliberately unsorted)
ins_tbl:
        .byte <200, >200, 15, <TGT_A, >TGT_A, $AA, $FF, 0
        .byte <80,  >80,  20, <TGT_B, >TGT_B, $55, $0F, 0
        .byte <120, >120, 10, <TGT_C, >TGT_C, $33, $FF, 0
        .byte <80,  >80,  10, <TGT_D, >TGT_D, $77, $F0, 0
        .byte <311, >311, 63, <TGT_E, >TGT_E, $99, $FF, 0
        .byte <0,   >0,   1,  <TGT_F, >TGT_F, $11, $FF, 0

; Expected sorted order (by line, then cycle; byte 7 = 0)
exp_tbl:
        .byte <0,   >0,   1,  <TGT_F, >TGT_F, $11, $FF, 0
        .byte <80,  >80,  10, <TGT_D, >TGT_D, $77, $F0, 0
        .byte <80,  >80,  20, <TGT_B, >TGT_B, $55, $0F, 0
        .byte <120, >120, 10, <TGT_C, >TGT_C, $33, $FF, 0
        .byte <200, >200, 15, <TGT_A, >TGT_A, $AA, $FF, 0
        .byte <311, >311, 63, <TGT_E, >TGT_E, $99, $FF, 0

entry_g:
        .byte <150, >150, 10, <TGT_G, >TGT_G, $42, $FF, 0, $FF, $FF
entry_h:
        .byte <160, >160, 10, <TGT_H, >TGT_H, $24, $FF, 0, $FF, $FF

        .segment "CODE"
        .include "copper_common.inc"
