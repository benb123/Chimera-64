; SPDX-License-Identifier: GPL-3.0-or-later
; t2_copper_edit_timing.s - T2: Copper v2 edit timing across raster positions
;
; Spec (README.md, "Copper: what a program sees", Version 2):
;   - Each edit is queued and made once the beam has passed its place in the frame (a clear: the last of its
;     entries), so it takes effect the next time the beam gets there.
;   - The edits are made in the order sent, so a batch sent within a frame takes effect in one frame, wherever
;     the beam was.
;   - A write already made this frame stays in RAM: clear target bytes yourself.
;   - Status ($D6DF read): bit 7 unlocked, bit 6 edits in queue, bits 0-3 version (2).
;   - In 80 columns the copper's frame starts at line 260.
;
; What it tests (runs in 40 columns OR 80 columns at 1MHz, screen ON):
;   1. Unlock copper and confirm (status & $8F) == $82.
;   2. For a single RAM entry writing TGT ($4000) at line L=120, cycle 10, from 8 raster positions:
;        P = 40 (before L, before 40-col badline start)
;        P = 80 (before L, after badline start)
;        P = 114 (just before L)
;        P = 126 (just after L)
;        P = 200 (between L and 260)
;        P = 255 (just before 260)
;        P = 266 (just after 260)
;        P = 305 (near 311->0 wrap)
;      Test four edit operations:
;        op 0: Value change ($11 -> $22)
;        op 1: Remove entry ($11 -> no write, i.e. $00 after clearing)
;        op 2: Clear lines 118..122 ($11 -> $00)
;        op 3: Clear all ($11 -> $00)
;      After clearing TGT explicitly before the final store,
;      observe 4 consecutive passes of line L (Pass 0..3):
;        - Pass 0: old or new allowed (never a third value like $00 on value change)
;        - Pass 1..3: MUST be new value, and status bit 6 (queued) MUST be 0.
;      (See handover note: README says edits take effect the next time the beam passes; first_effect frame 0 or 1
;       is recorded in the timing table at $4120 so any unexpected timing is visible.)
;   3. Atomic batch sub-test: two entries at line L=120 (cycles 10 & 11) writing TGT ($4000) and TGT2 ($4001)
;      both = $11. From each raster position P, send a value change to $22 for both back-to-back within a single
;      frame. Verify NO frame shows a mix ($11/$22 or $22/$11), and both reach $22 within 1 frame.
;
; Board settings: 6510:1 (1MHz), no cart, screen ON. Run twice:
;   - once with 40 columns (boot 80, then PRINT CHR$(27)"X")
;   - once with 80 columns (!w80 boot on)
;
; Build:
;   sh src/tests/C64/copper/build.sh
; Run:
;   python3 tools/c64term.py load src/tests/C64/copper/t2_copper_edit_timing.prg --run --exit 30
; Expected time: ~4-6 seconds (PAL).
;
; Result at $D7FF: $00 pass, $FF fail.
; Summary at $4100: +0 magic ($A5 done), +1/+2 fail count, +3 log count, +4 overflow, +5 last status.
; Timing table at $4120 (32 bytes = 4 ops x 8 positions): first pass index (0..3, or $FF never) where edit took effect.
; Failure log at $4200 (8 bytes/record):
;   +0 check_id: 1=unlock, 2=baseline not $11, 3=pass0 bad val, 4=pass1+ wrong val, 5=bit6 still set,
;                6=atomic batch mixed frame, 7=atomic batch pass1+ wrong
;   +1 pass index (0..3)
;   +2 (op << 4) | pos_idx
;   +3 expected value
;   +4 actual value (or TGT for batch)
;   +5 status read after pass (or TGT2 for batch)
;   +6 raster pos lo
;   +7 raster pos hi

        .include "copper_defs.inc"

TEST_LINE = 120
TEST_CYC  = 10
TGT1      = TGT_BASE + 0        ; $4000
TGT2      = TGT_BASE + 1        ; $4001
OLD_VAL   = $11
NEW_VAL   = $22
TIME_TBL  = $4120               ; 32 bytes: first_effect pass index for each (op, pos_idx)

; Local vars (in RAM below $4200 to keep ZP tidy)
v_pos     = $4140
v_op      = $4141
v_pass    = $4142
v_first   = $4143
v_exp0    = $4144
v_exp1    = $4145
v_stat    = $4146
v_t1      = $4147
v_t2      = $4148
v_plo     = $4149
v_phi     = $414A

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
        ldx #31
        lda #$FF
@ct:    sta TIME_TBL,x
        dex
        bpl @ct

        ; Unlock and check version
        jsr cl_unlock
        sta SUM_BASE + 5
        and #$8F
        cmp #$82
        beq @unlocked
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

@unlocked:
        ; ---- Part 1: single entry, 4 ops x 8 raster positions ----
        lda #0
        sta v_op
@op_loop:
        lda #0
        sta v_pos
@pos_loop:
        jsr run_one_edit
        inc v_pos
        lda v_pos
        cmp #8
        bne @pos_loop
        inc v_op
        lda v_op
        cmp #4
        bne @op_loop

        ; ---- Part 2: atomic batch (2 entries at line 120 cycles 10 & 11) ----
        lda #0
        sta v_pos
@bpos_loop:
        jsr run_atomic_batch
        inc v_pos
        lda v_pos
        cmp #8
        bne @bpos_loop

done:
        jsr cl_clear_all
        jsr cl_wait_idle
        jsr finish_test
        cli
        rts

; -------------------------------------------------------------------------
; run_one_edit: test (v_op, v_pos)
; -------------------------------------------------------------------------
run_one_edit:
        ldx v_pos
        lda pos_lo,x
        sta v_plo
        lda pos_hi,x
        sta v_phi

        ; Reset list to single live entry: L=120, cyc=10, addr=TGT1, val=OLD_VAL, mask=$FF
        jsr cl_clear_all
        jsr cl_wait_idle
        jsr setup_entry_old
        jsr cl_wait_idle

        ; Warm up: wait for a clean pass of line 120 and confirm baseline OLD_VAL fires
        jsr wait_before_L       ; line 20..30
        lda #0
        sta TGT1
        jsr wait_after_L        ; line 135..160
        lda TGT1
        cmp #OLD_VAL
        beq @base_ok
        lda #2                  ; baseline failed
        jsr make_ctx
        lda #OLD_VAL
        sta log_exp
        lda TGT1
        sta log_act
        lda v_plo
        sta log_ex0
        lda v_phi
        sta log_ex1
        lda #0
        sta log_sub
        sta log_det
        jsr log_fail
        rts

@base_ok:
        ; Prepare the edit buffer for v_op
        jsr prepare_op_edit

        ; Only byte 8 submits an edit. Stage bytes 1-7 before the raster
        ; wait so the send loop cannot straddle line 120 or the frame edge.
        ldx #0
@stage: lda ed_buf,x
        sta CLDATA
        inx
        cpx #7
        bne @stage
        jsr wait_position
        lda ed_op
        sta CLDATA
        jsr record_position
        jsr wait_if_past_L

@observe_passes:
        lda #$FF
        sta v_first
        lda #0
        sta v_pass
@pass_lp:
        jsr wait_after_L
        lda TGT1
        sta v_t1
        lda CLCTRL
        sta v_stat
        ; Clear TGT1 right now (we are at line 135..160, after L) for the next frame
        lda #0
        sta TGT1

        ; Record first pass where actual == expected new value
        lda v_t1
        cmp v_exp1
        bne @chk_val
        lda v_first
        cmp #$FF
        bne @chk_val
        lda v_pass
        sta v_first

@chk_val:
        lda v_pass
        bne @pass_1plus
        ; Pass 0: must be either old (v_exp0) or new (v_exp1)
        lda v_t1
        cmp v_exp0
        beq @chk_next
        cmp v_exp1
        beq @chk_next
        lda #3                  ; pass 0 unexpected value
        jsr log_timing_fail
        jmp @chk_next

@pass_1plus:
        ; Pass 1..3: must equal v_exp1, and bit 6 (queued) must be clear
        lda v_t1
        cmp v_exp1
        beq @chk_q
        lda #4                  ; pass 1+ wrong value
        jsr log_timing_fail
@chk_q:
        lda v_stat
        and #$40
        beq @chk_next
        lda #5                  ; queued bit 6 still set after >=1 frame
        jsr log_timing_fail

@chk_next:
        inc v_pass
        lda v_pass
        cmp #4
        beq @save_tbl
        jsr wait_before_L
        jmp @pass_lp

@save_tbl:
        ; Store v_first into TIME_TBL[op*8 + pos]
        lda v_op
        asl a
        asl a
        asl a
        ora v_pos
        tax
        lda v_first
        sta TIME_TBL,x
        rts

; -------------------------------------------------------------------------
; run_atomic_batch: two entries at L=120 (cyc 10 & 11), change both $11->$22
; -------------------------------------------------------------------------
run_atomic_batch:
        ldx v_pos
        lda pos_lo,x
        sta v_plo
        lda pos_hi,x
        sta v_phi

        jsr cl_clear_all
        jsr cl_wait_idle
        jsr setup_entry_old     ; TGT1 = $11 at L=120, cyc=10
        ; Add TGT2 = $11 at L=120, cyc=11
        lda #<TEST_LINE
        sta ed_llo
        lda #>TEST_LINE
        sta ed_lhi
        lda #TEST_CYC+1
        sta ed_cyc
        lda #<TGT2
        sta ed_alo
        lda #>TGT2
        sta ed_ahi
        lda #OLD_VAL
        sta ed_val
        lda #$FF
        sta ed_msk
        lda #0
        sta ed_op
        jsr cl_send
        jsr cl_wait_idle

        ; Warm up baseline
        jsr wait_before_L
        lda #0
        sta TGT1
        sta TGT2
        jsr wait_after_L
        lda TGT1
        cmp #OLD_VAL
        bne @bbad
        lda TGT2
        cmp #OLD_VAL
        beq @bok
@bbad:  lda #2
        sta log_id
        lda #$B0
        sta log_sub
        lda v_pos
        sta log_ctx
        lda #OLD_VAL
        sta log_exp
        lda TGT1
        sta log_act
        lda TGT2
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail
        rts

@bok:   ; Stage the first seven bytes and send the rest without a loop.
        .repeat 7, i
        lda batch_new+i
        sta CLDATA
        .endrepeat
        jsr wait_position
        .repeat 9, i
        lda batch_new+7+i
        sta CLDATA
        .endrepeat
        jsr record_position
        jsr wait_if_past_L

@bobs:
        lda #0
        sta v_pass
@blp:   jsr wait_after_L
        lda TGT1
        sta v_t1
        lda TGT2
        sta v_t2
        lda #0
        sta TGT1
        sta TGT2

        ; Check no mix: TGT1 must equal TGT2!
        lda v_t1
        cmp v_t2
        beq @bno_mix
        lda #6                  ; mixed frame!
        sta log_id
        lda v_pass
        sta log_sub
        lda v_pos
        sta log_ctx
        lda #NEW_VAL
        sta log_exp
        lda v_t1
        sta log_act
        lda v_t2
        sta log_ex0
        lda v_plo
        sta log_ex1
        lda v_phi
        sta log_det
        jsr log_fail

@bno_mix:
        lda v_pass
        bne @require_new
        lda v_t1
        cmp #OLD_VAL
        beq @bnext
@require_new:
        ; Pass 1..3: both must be NEW_VAL
        lda v_t1
        cmp #NEW_VAL
        bne @bwrong
        lda v_t2
        cmp #NEW_VAL
        beq @bnext
@bwrong:
        lda #7
        sta log_id
        lda v_pass
        sta log_sub
        lda v_pos
        sta log_ctx
        lda #NEW_VAL
        sta log_exp
        lda v_t1
        sta log_act
        lda v_t2
        sta log_ex0
        lda v_plo
        sta log_ex1
        lda v_phi
        sta log_det
        jsr log_fail

@bnext: inc v_pass
        lda v_pass
        cmp #4
        beq @bdone
        jsr wait_before_L
        jmp @blp
@bdone: rts

batch_new:
        .byte TEST_LINE, 0, TEST_CYC,   <TGT1, >TGT1, NEW_VAL, $FF, 0
        .byte TEST_LINE, 0, TEST_CYC+1, <TGT2, >TGT2, NEW_VAL, $FF, 0

wait_position:
        lda v_plo
        ldy v_phi
        jsr wait_raster_eq
        ; Even the latest pre-L window ends at 117. Clear before sending.
        lda #0
        sta TGT1
        sta TGT2
        rts

record_position:
        ; Record the observed raster immediately after the final store.
        jsr read_raster
        sta v_plo
        sty v_phi
        rts

wait_if_past_L:
        ; For a send after L, avoid sampling the tail of the current pass.
        ldx v_pos
        cpx #3
        bcc @done
        jmp wait_before_L
@done:  rts

setup_entry_old:
        lda #<TEST_LINE
        sta ed_llo
        lda #>TEST_LINE
        sta ed_lhi
        lda #TEST_CYC
        sta ed_cyc
        lda #<TGT1
        sta ed_alo
        lda #>TGT1
        sta ed_ahi
        lda #OLD_VAL
        sta ed_val
        lda #$FF
        sta ed_msk
        lda #0
        sta ed_op
        jmp cl_send

prepare_op_edit:
        lda #OLD_VAL
        sta v_exp0
        lda v_op
        beq @set_new
        cmp #1
        beq @rem
        cmp #2
        beq @clrlines
        ; op 3: clear all
        lda #0
        sta v_exp1
        ldx #6
@z3:    sta ed_buf,x
        dex
        bpl @z3
        lda #3
        sta ed_op
        rts
@set_new:
        lda #NEW_VAL
        sta v_exp1
        lda #<TEST_LINE
        sta ed_llo
        lda #>TEST_LINE
        sta ed_lhi
        lda #TEST_CYC
        sta ed_cyc
        lda #<TGT1
        sta ed_alo
        lda #>TGT1
        sta ed_ahi
        lda #NEW_VAL
        sta ed_val
        lda #$FF
        sta ed_msk
        lda #0
        sta ed_op
        rts
@rem:
        lda #0
        sta v_exp1
        lda #<TEST_LINE
        sta ed_llo
        lda #>TEST_LINE
        sta ed_lhi
        lda #TEST_CYC
        sta ed_cyc
        lda #<TGT1
        sta ed_alo
        lda #>TGT1
        sta ed_ahi
        lda #0
        sta ed_val
        lda #$FF
        sta ed_msk
        lda #1
        sta ed_op
        rts
@clrlines:
        lda #0
        sta v_exp1
        lda #<(TEST_LINE - 2)
        sta ed_llo
        lda #>(TEST_LINE - 2)
        sta ed_lhi
        lda #0
        sta ed_cyc
        lda #<(TEST_LINE + 2)
        sta ed_alo
        lda #>(TEST_LINE + 2)
        sta ed_ahi
        lda #0
        sta ed_val
        sta ed_msk
        lda #2
        sta ed_op
        rts

wait_before_L:
        lda #15
        ldy #30
        jmp wait_line_range_lo

wait_after_L:
        lda #135
        ldy #160
        jmp wait_line_range_lo

make_ctx:
        sta log_id
        lda v_op
        asl a
        asl a
        asl a
        asl a
        ora v_pos
        sta log_ctx
        rts

log_timing_fail:
        jsr make_ctx
        lda v_pass
        sta log_sub
        lda v_exp1
        sta log_exp
        lda v_t1
        sta log_act
        lda v_stat
        sta log_ex0
        lda v_plo
        sta log_ex1
        lda v_phi
        sta log_det
        jmp log_fail

; 8 raster positions covering before L, just before/after L, before/after 260, near wrap 311->0
pos_lo: .byte <40, <80, <114, <126, <200, <255, <266, <305
pos_hi: .byte >40, >80, >114, >126, >200, >255, >266, >305

        .segment "CODE"
        .include "copper_common.inc"
