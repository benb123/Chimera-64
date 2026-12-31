; SPDX-License-Identifier: GPL-3.0-or-later
; t3_copper_refusals.s - T3: Copper v2 refusals, queue full/drop, and status bits
;
; Spec (README.md, "Copper: what a program sees", Version 2):
;   - Status ($D6DF read): bit 7 unlocked, bit 6 edits in queue, bit 5 refused or dropped since status was
;     last read (clears on read), bit 4 queue full (63 edits), bits 0-3 version (2).
;   - Refused edits (status bit 5, list unchanged):
;       * line > 311
;       * cycle outside 1-63 (0, 64, 255)
;       * op > 3 (4, $FF)
;       * mask != $FF on $D019, $D01E, $D01F, SID ($D4xx), CIA ($DCxx, $DDxx)
;       * a set making more than 128 groups
;       * a group over 24 writes
;       * a 256th entry
;   - Queue holds 63 edits: bit 4 set when full; 64th edit dropped (bit 5 set).
;
; Board settings: 6510:1 (1MHz), no cart (40 cols OR 80 cols).
; Build:
;   sh src/tests/C64/copper/build.sh
; Run:
;   python3 tools/c64term.py load src/tests/C64/copper/t3_copper_refusals.prg --run --exit 30
; Expected time: ~3-5 seconds.
;
; Result at $D7FF: $00 pass, $FF fail.
; Summary at $4100: +0 magic ($A5 done), +1/+2 fail count, +3 log count, +4 overflow, +5 unlock status.
; Failure log at $4200 (8 bytes/record):
;   +0 check_id:
;       1 = unlock/version status != $82 (masked $8F)
;       2 = bit 5 did not clear on second read
;       3 = refused edit did NOT set bit 5
;       4 = refused edit leaked into live list (count mismatch)
;       5 = queue full bit 4 wrong (set too early or not set at 63)
;       6 = 64th queued edit did NOT set dropped bit 5
;       7 = live list count mismatch after queue drain / fill
;       8 = valid fill edit unexpectedly set bit 5 or timed out
;       9 = bit 5 did not clear after refusal
;   +1 sub_id (case index)
;   +2 context (expected count lo or edit index)
;   +3 expected byte
;   +4 actual byte
;   +5 status read 1 (accumulated)
;   +6 status read 2 (after clear)
;   +7 actual entry count lo

        .include "copper_defs.inc"

TGT1     = TGT_BASE + 0         ; $4000
v_case   = $4140
v_cnt    = $4141
v_i      = $4142
v_j      = $4143
v_s1     = $4144
v_s2     = $4145
v_lcnt   = $4146
v_lhi    = $4147
v_line   = $4148
v_cyc    = $4149
v_ecnt   = $414A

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

        ; ---- 1. Unlock & version ----
        jsr cl_unlock
        sta SUM_BASE + 5
        and #$8F
        cmp #$82
        beq @ver_ok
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

@ver_ok:
        jsr cl_clear_all
        jsr cl_wait_idle
        ; Verify bit 5 clears on read
        lda CLCTRL              ; first read clears any stale bit 5
        lda CLCTRL
        sta v_s2
        and #$20
        beq @b5_ok
        lda #2
        sta log_id
        lda #0
        sta log_sub
        sta log_ctx
        sta log_exp
        lda v_s2
        sta log_act
        sta log_ex1
        lda #0
        sta log_ex0
        sta log_det
        jsr log_fail

@b5_ok:
        ; ---- 2. Single-edit refusals on empty list (cases 0..12) ----
        lda #0
        sta v_case
@ref_lp:
        ldx v_case
        cpx #NUM_REFS
        beq @ref_done
        jsr test_refused_single
        inc v_case
        jmp @ref_lp
@ref_done:

        ; ---- 3. 129th group refused ----
        jsr test_128_groups

        ; ---- 4. 25th write in a group refused ----
        jsr test_24_group_size

        ; ---- 5. 256th entry refused ----
        jsr test_255_entries

        ; ---- 6. Queue full (63 edits -> bit 4) and 64th dropped (bit 5) ----
        jsr test_queue_full

done:
        jsr cl_clear_all
        jsr cl_wait_idle
        jsr finish_test
        cli
        rts

; -------------------------------------------------------------------------
; test_refused_single: sends refusal table entry v_case, checks bit 5 set once and list count == 0
; -------------------------------------------------------------------------
test_refused_single:
        jsr cl_clear_all
        jsr cl_wait_idle
        lda CLCTRL              ; clear bit 5
        ; Load 8 bytes from ref_tbl + v_case * 8
        lda v_case
        asl a
        asl a
        asl a
        tax
        ldy #0
@ld:    lda ref_tbl,x
        sta ed_buf,y
        inx
        iny
        cpy #8
        bne @ld
        jsr cl_send
        jsr cl_wait_idle_keep_b5
        sta v_s1
        lda CLCTRL              ; second read: bit 5 must now be 0
        sta v_s2
        ; Check bit 5 was set on v_s1
        lda v_s1
        and #$20
        bne @got_b5
        lda #3
        sta log_id
        lda v_case
        sta log_sub
        lda #0
        sta log_ctx
        lda #$20
        sta log_exp
        lda v_s1
        sta log_act
        sta log_ex0
        lda v_s2
        sta log_ex1
        lda #0
        sta log_det
        jsr log_fail
        jmp @chk_clr
@got_b5:
        lda v_s2
        and #$20
        beq @chk_clr
        lda #9                  ; bit 5 stayed set on second read!
        sta log_id
        lda v_case
        sta log_sub
        lda #0
        sta log_ctx
        sta log_exp
        lda v_s2
        sta log_act
        lda v_s1
        sta log_ex0
        lda v_s2
        sta log_ex1
        lda #0
        sta log_det
        jsr log_fail
@chk_clr:
        ; Live list must still be empty (count == 0)
        jsr count_list_entries
        lda v_lcnt
        ora v_lhi
        beq @ok
        lda #4
        sta log_id
        lda v_case
        sta log_sub
        lda #0
        sta log_ctx
        sta log_exp
        lda v_lcnt
        sta log_act
        lda v_s1
        sta log_ex0
        lda v_s2
        sta log_ex1
        lda v_lcnt
        sta log_det
@jmp_log:
        jmp log_fail
@ok:    rts

; -------------------------------------------------------------------------
; test_128_groups: add 128 valid entries on lines 60..187 (cycle 10), then try line 188
; -------------------------------------------------------------------------
test_128_groups:
        jsr cl_clear_all
        jsr cl_wait_idle
        lda CLCTRL
        lda #60
        sta v_line
        lda #0
        sta v_i
@fill:  ; Wait for queue room (bit 4 == 0)
        jsr wait_queue_room
        lda v_line
        sta ed_llo
        lda #0
        sta ed_lhi
        lda #10
        sta ed_cyc
        lda #<TGT1
        sta ed_alo
        lda #>TGT1
        sta ed_ahi
        lda #$55
        sta ed_val
        lda #$FF
        sta ed_msk
        lda #0
        sta ed_op
        jsr cl_send
        inc v_line
        inc v_i
        lda v_i
        cmp #128
        bne @fill
        jsr cl_wait_idle_keep_b5
        sta v_s1
        and #$20
        beq @f_ok
        lda #8
        sta log_id
        lda #128
        sta log_sub
        lda #0
        sta log_ctx
        sta log_exp
        lda v_s1
        sta log_act
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail
@f_ok:
        lda CLCTRL              ; clear bit 5
        ; Try 129th group on line 188, cycle 10
        lda #188
        sta ed_llo
        lda #0
        sta ed_lhi
        lda #10
        sta ed_cyc
        lda #<TGT1
        sta ed_alo
        lda #>TGT1
        sta ed_ahi
        lda #$AA
        sta ed_val
        lda #$FF
        sta ed_msk
        lda #0
        sta ed_op
        jsr cl_send
        jsr cl_wait_idle_keep_b5
        sta v_s1
        lda CLCTRL
        sta v_s2
        lda v_s1
        and #$20
        bne @r_ok
        lda #3
        sta log_id
        lda #129
        sta log_sub
        lda #128
        sta log_ctx
        lda #$20
        sta log_exp
        lda v_s1
        sta log_act
        sta log_ex0
        lda v_s2
        sta log_ex1
        lda #0
        sta log_det
        jsr log_fail
@r_ok:  jsr count_list_entries
        lda v_lhi
        bne @c_bad
        lda v_lcnt
        cmp #128
        beq @c_ok
@c_bad: lda #7
        sta log_id
        lda #129
        sta log_sub
        lda #128
        sta log_ctx
        sta log_exp
        lda v_lcnt
        sta log_act
        lda v_s1
        sta log_ex0
        lda v_s2
        sta log_ex1
        lda v_lcnt
        sta log_det
        jsr log_fail
@c_ok:  rts

; -------------------------------------------------------------------------
; test_24_group_size: 24 consecutive writes on line 100 (cycles 1..24), then cycle 25
; -------------------------------------------------------------------------
test_24_group_size:
        jsr cl_clear_all
        jsr cl_wait_idle
        lda CLCTRL
        lda #1
        sta v_cyc
@fill:  jsr wait_queue_room
        lda #100
        sta ed_llo
        lda #0
        sta ed_lhi
        lda v_cyc
        sta ed_cyc
        lda #<TGT1
        sta ed_alo
        lda #>TGT1
        sta ed_ahi
        lda v_cyc
        sta ed_val
        lda #$FF
        sta ed_msk
        lda #0
        sta ed_op
        jsr cl_send
        inc v_cyc
        lda v_cyc
        cmp #25
        bne @fill
        jsr cl_wait_idle_keep_b5
        sta v_s1
        and #$20
        beq @f_ok
        lda #8
        sta log_id
        lda #24
        sta log_sub
        lda #0
        sta log_ctx
        sta log_exp
        lda v_s1
        sta log_act
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail
@f_ok:  lda CLCTRL
        ; 25th write in the same group (cycle 25)
        lda #100
        sta ed_llo
        lda #0
        sta ed_lhi
        lda #25
        sta ed_cyc
        lda #<TGT1
        sta ed_alo
        lda #>TGT1
        sta ed_ahi
        lda #$EE
        sta ed_val
        lda #$FF
        sta ed_msk
        lda #0
        sta ed_op
        jsr cl_send
        jsr cl_wait_idle_keep_b5
        sta v_s1
        lda CLCTRL
        sta v_s2
        lda v_s1
        and #$20
        bne @r_ok
        lda #3
        sta log_id
        lda #25
        sta log_sub
        lda #24
        sta log_ctx
        lda #$20
        sta log_exp
        lda v_s1
        sta log_act
        sta log_ex0
        lda v_s2
        sta log_ex1
        lda #0
        sta log_det
        jsr log_fail
@r_ok:  jsr count_list_entries
        lda v_lhi
        bne @c_bad
        lda v_lcnt
        cmp #24
        beq @c_ok
@c_bad: lda #7
        sta log_id
        lda #25
        sta log_sub
        lda #24
        sta log_ctx
        sta log_exp
        lda v_lcnt
        sta log_act
        lda v_s1
        sta log_ex0
        lda v_s2
        sta log_ex1
        lda v_lcnt
        sta log_det
        jsr log_fail
@c_ok:  rts

; -------------------------------------------------------------------------
; test_255_entries: 12 lines x 20 cycles (240) + 1 line x 15 cycles (15) = 255 entries
; in 13 groups, then try 256th entry on line 220 cycle 10.
; -------------------------------------------------------------------------
test_255_entries:
        jsr cl_clear_all
        jsr cl_wait_idle
        lda CLCTRL
        lda #0
        sta v_ecnt
        lda #60
        sta v_line
@ln_lp: lda #1
        sta v_cyc
@cy_lp: jsr wait_queue_room
        lda v_line
        sta ed_llo
        lda #0
        sta ed_lhi
        lda v_cyc
        sta ed_cyc
        lda #<TGT1
        sta ed_alo
        lda #>TGT1
        sta ed_ahi
        lda v_ecnt
        sta ed_val
        lda #$FF
        sta ed_msk
        lda #0
        sta ed_op
        jsr cl_send
        inc v_ecnt
        lda v_ecnt
        cmp #255
        beq @filled
        inc v_cyc
        lda v_cyc
        cmp #21                 ; 20 writes per line (cycles 1..20)
        bne @cy_lp
        inc v_line
        jmp @ln_lp
@filled:
        jsr cl_wait_idle_keep_b5
        sta v_s1
        and #$20
        beq @f_ok
        lda #8
        sta log_id
        lda #255
        sta log_sub
        lda #0
        sta log_ctx
        sta log_exp
        lda v_s1
        sta log_act
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail
@f_ok:  lda CLCTRL
        ; 256th entry on a separate line (220, cycle 10)
        lda #220
        sta ed_llo
        lda #0
        sta ed_lhi
        lda #10
        sta ed_cyc
        lda #<TGT1
        sta ed_alo
        lda #>TGT1
        sta ed_ahi
        lda #$FF
        sta ed_val
        lda #$FF
        sta ed_msk
        lda #0
        sta ed_op
        jsr cl_send
        jsr cl_wait_idle_keep_b5
        sta v_s1
        lda CLCTRL
        sta v_s2
        lda v_s1
        and #$20
        bne @r_ok
        lda #3
        sta log_id
        lda #255
        sta log_sub
        lda #255
        sta log_ctx
        lda #$20
        sta log_exp
        lda v_s1
        sta log_act
        sta log_ex0
        lda v_s2
        sta log_ex1
        lda #0
        sta log_det
        jsr log_fail
@r_ok:  jsr count_list_entries
        lda v_lhi
        bne @c_bad
        lda v_lcnt
        cmp #255
        beq @c_ok
@c_bad: lda #7
        sta log_id
        lda #255
        sta log_sub
        lda #255
        sta log_ctx
        sta log_exp
        lda v_lcnt
        sta log_act
        lda v_s1
        sta log_ex0
        lda v_s2
        sta log_ex1
        lda v_lcnt
        sta log_det
        jsr log_fail
@c_ok:  rts

; -------------------------------------------------------------------------
; test_queue_full: hold queue, send 62 (bit4=0), 63rd (bit4=1, bit5=0), 64th (bit5=1), release, expect 63 live
; -------------------------------------------------------------------------
test_queue_full:
        jsr cl_clear_all
        jsr cl_wait_idle
        lda CLCTRL              ; clear bit 5
        lda #1
        sta CLCTRL              ; HOLD queue
        lda #0
        sta v_i
        lda #60
        sta v_line
@q62:   jsr send_line_tgt
        inc v_line
        inc v_i
        lda v_i
        cmp #62
        bne @q62
        lda CLCTRL
        sta v_s1
        and #$10
        beq @b4_62_ok
        lda #5                  ; full bit set too early at 62
        sta log_id
        lda #62
        sta log_sub
        lda #0
        sta log_ctx
        sta log_exp
        lda v_s1
        sta log_act
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail
@b4_62_ok:
        ; 63rd edit
        jsr send_line_tgt
        lda CLCTRL
        sta v_s1
        and #$10
        bne @b4_63_ok
        lda #5                  ; full bit NOT set at 63
        sta log_id
        lda #63
        sta log_sub
        lda #0
        sta log_ctx
        lda #$10
        sta log_exp
        lda v_s1
        sta log_act
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail
@b4_63_ok:
        lda v_s1
        and #$20
        beq @b5_63_ok
        lda #8                  ; 63rd unexpectedly dropped/refused
        sta log_id
        lda #63
        sta log_sub
        lda #0
        sta log_ctx
        sta log_exp
        lda v_s1
        sta log_act
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail
@b5_63_ok:
        ; 64th edit -> must be dropped (bit 5 set)
        inc v_line
        jsr send_line_tgt
        lda CLCTRL
        sta v_s1
        and #$20
        bne @b5_64_ok
        lda #6                  ; 64th edit did not set bit 5!
        sta log_id
        lda #64
        sta log_sub
        lda #0
        sta log_ctx
        lda #$20
        sta log_exp
        lda v_s1
        sta log_act
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail
@b5_64_ok:
        ; Release queue and drain
        lda #0
        sta CLCTRL
        jsr cl_wait_idle
        jsr count_list_entries
        lda v_lhi
        bne @q_bad
        lda v_lcnt
        cmp #63
        beq @q_ok
@q_bad: lda #7
        sta log_id
        lda #63
        sta log_sub
        lda #63
        sta log_ctx
        sta log_exp
        lda v_lcnt
        sta log_act
        lda v_s1
        sta log_ex0
        lda #0
        sta log_ex1
        lda v_lcnt
        sta log_det
        jsr log_fail
@q_ok:  rts

send_line_tgt:
        lda v_line
        sta ed_llo
        lda #0
        sta ed_lhi
        lda #10
        sta ed_cyc
        lda #<TGT1
        sta ed_alo
        lda #>TGT1
        sta ed_ahi
        lda v_line
        sta ed_val
        lda #$FF
        sta ed_msk
        lda #0
        sta ed_op
        jmp cl_send

wait_queue_room:
        ldx #0
        ldy #0
@lp:    lda CLCTRL
        and #$10
        beq @ok
        dex
        bne @lp
        dey
        bne @lp
@ok:    rts

; count_list_entries: counts entries in live list until line == $FFFF (max 300 safety cap)
; Output: v_lcnt (lo), v_lhi (hi).
count_list_entries:
        lda #0
        ldy #0
        jsr cl_set_raddr
        sta v_lcnt
        sta v_lhi
@lp:    lda CLDATA              ; line lo
        sta zp_t0
        lda CLDATA              ; line hi
        cmp #$FF
        bne @more
        lda zp_t0
        cmp #$FF
        beq @done
@more:  ; skip remaining 6 bytes of entry
        ldx #6
@sk:    lda CLDATA
        dex
        bne @sk
        inc v_lcnt
        bne @cap
        inc v_lhi
@cap:   lda v_lhi
        cmp #2                  ; safety cap (512 entries)
        bne @lp
@done:  rts

; ---- Single-edit refusal table (8 bytes each: llo, lhi, cyc, alo, ahi, val, msk, op) ----
NUM_REFS = 13
ref_tbl:
        ; 0: line = 312 ($0138)
        .byte <312, >312, 10, <TGT1, >TGT1, $11, $FF, 0
        ; 1: line = $FFFF
        .byte $FF, $FF, 10, <TGT1, >TGT1, $11, $FF, 0
        ; 2: cycle = 0
        .byte 100, 0, 0, <TGT1, >TGT1, $11, $FF, 0
        ; 3: cycle = 64
        .byte 100, 0, 64, <TGT1, >TGT1, $11, $FF, 0
        ; 4: cycle = 255
        .byte 100, 0, 255, <TGT1, >TGT1, $11, $FF, 0
        ; 5: op = 4
        .byte 100, 0, 10, <TGT1, >TGT1, $11, $FF, 4
        ; 6: op = $FF
        .byte 100, 0, 10, <TGT1, >TGT1, $11, $FF, $FF
        ; 7: clear lines last line = 312
        .byte 100, 0, 0, <312, >312, 0, 0, 2
        ; 8: mask != $FF on $D019
        .byte 100, 0, 10, <$D019, >$D019, $01, $01, 0
        ; 9: mask != $FF on $D01E
        .byte 100, 0, 10, <$D01E, >$D01E, $01, $01, 0
        ; 10: mask != $FF on $D01F
        .byte 100, 0, 10, <$D01F, >$D01F, $01, $01, 0
        ; 11: mask != $FF on SID $D400
        .byte 100, 0, 10, <$D400, >$D400, $0F, $0F, 0
        ; 12: mask != $FF on CIA1 $DC00
        .byte 100, 0, 10, <$DC00, >$DC00, $0F, $0F, 0

        .segment "CODE"
        .include "copper_common.inc"
