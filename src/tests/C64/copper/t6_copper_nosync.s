; SPDX-License-Identifier: GPL-3.0-or-later
; t6_copper_nosync.s - T6: Copper v2 behaviour with no sync (DEN off / blanked 40-column screen)
;
; Spec (README.md, "Copper: what a program sees", "Limits and timing"):
;   - On the 40 column screen the copper syncs to the first badline (line 48 + YSCROLL), so it needs the
;     display on (DEN set); with no badlines for 45ms it stops until they're back.
;
; What it tests (40 columns, 1MHz, screen ON initially):
;   1. Unlock copper, verify (status & $8F) == $82.
;   2. Install two RAM entries:
;        - line 100, cycle 10 -> TGT1 ($4000) = $A5
;        - line 200, cycle 10 -> TGT2 ($4001) = $5A
;   3. Verify baseline: both fire on 3 consecutive frames, and at the right lines (TGT1 == 0 at line 80,
;      $A5 at line 120; TGT2 == 0 at line 180, $5A at line 220).
;   4. Blank screen ($D011 = $0B, DEN off -> no badlines) for 10 frames (~200ms, well past 45ms).
;      During frames 4..9 (after >60ms blanked), verify NO writes happen (TGT1 == 0 and TGT2 == 0).
;   5. Turn DEN back on ($D011 = $1B) before badlines (at raster line 10..20).
;   6. Check next 5 frames:
;        - Frame 0 or 1 after DEN back on: must resume writing BOTH entries in step at the right lines!
;        - Frames 2..4: must keep running in step at the right lines!
;
; Board settings: 6510:1 (1MHz), 40 columns (boot 80, then PRINT CHR$(27)"X"), no cart.
; Build:
;   sh src/tests/C64/copper/build.sh
; Run:
;   python3 tools/c64term.py load src/tests/C64/copper/t6_copper_nosync.prg --run --exit 30
; Expected time: ~1 second.
;
; Result at $D7FF: $00 pass, $FF fail.
; Summary at $4100: +0 magic ($A5 done), +1/+2 fail count, +3 log count, +4 overflow, +5 unlock status,
;                   +6 resume frame index (0..4, or $FF never), +7 blanked frames with writes (0..9).
; Failure log at $4200 (8 bytes/record):
;   +0 check_id:
;       1 = unlock/version != $82
;       2 = baseline wrong (line timing or value)
;       3 = copper wrote while screen blanked (frame >= 4 after DEN off)
;       4 = copper did NOT resume in step within 2 frames of DEN back on
;       5 = copper drifted / missed write on resumed frames 2..4
;   +1 frame index
;   +2 stage (0=before L1, 1=after L1 before L2, 2=after L2)
;   +3 expected value
;   +4 actual TGT1
;   +5 actual TGT2
;   +6 extra0
;   +7 extra1

        .include "copper_defs.inc"

TGT1    = TGT_BASE + 0          ; $4000 (line 100)
TGT2    = TGT_BASE + 1          ; $4001 (line 200)
VAL1    = $A5
VAL2    = $5A

v_frame = $4140
v_t1a   = $4141
v_t2a   = $4142
v_t1b   = $4143
v_t2b   = $4144
v_t1c   = $4145
v_t2c   = $4146
v_resf  = $4147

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
        lda #$FF
        sta SUM_BASE + 6
        sta v_resf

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
        lda #$1B                ; ensure DEN on, YSCROLL=3
        sta $D011
        jsr cl_clear_all
        jsr cl_wait_idle

        ; Entry 1: line 100, cyc 10 -> TGT1 = VAL1
        lda #100
        sta ed_llo
        lda #0
        sta ed_lhi
        lda #10
        sta ed_cyc
        lda #<TGT1
        sta ed_alo
        lda #>TGT1
        sta ed_ahi
        lda #VAL1
        sta ed_val
        lda #$FF
        sta ed_msk
        lda #0
        sta ed_op
        jsr cl_send

        ; Entry 2: line 200, cyc 10 -> TGT2 = VAL2
        lda #200
        sta ed_llo
        lda #<TGT2
        sta ed_alo
        lda #>TGT2
        sta ed_ahi
        lda #VAL2
        sta ed_val
        jsr cl_send
        jsr cl_wait_idle

        ; ---- 1. Baseline: 3 frames in step ----
        lda #0
        sta v_frame
@base:  jsr sample_frame
        jsr is_in_step
        beq @bok
        lda #2
        jsr log_sample_fail
@bok:   inc v_frame
        lda v_frame
        cmp #3
        bne @base

        ; ---- 2. Blank screen (DEN off) for 10 frames (~200ms > 45ms) ----
        lda #10
        ldy #20
        jsr wait_line_range_lo
        lda #$0B
        sta $D011
        lda #0
        sta v_frame
@blk:   lda #10
        ldy #20
        jsr wait_line_range_lo
        lda #0
        sta TGT1
        sta TGT2
        lda #220
        ldy #240
        jsr wait_line_range_lo
        lda TGT1
        ora TGT2
        beq @blk_nx
        inc SUM_BASE + 7
        lda v_frame
        cmp #4                  ; allow frames 0..3 (~60-80ms) for 45ms timeout to expire
        bcc @blk_nx
        lda #3
        sta log_id
        lda v_frame
        sta log_sub
        lda #2
        sta log_ctx
        lda #0
        sta log_exp
        lda TGT1
        sta log_act
        lda TGT2
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail
@blk_nx:
        inc v_frame
        lda v_frame
        cmp #10
        bne @blk

        ; ---- 3. Turn DEN back on at line 10..20, check next 5 frames ----
        lda #10
        ldy #20
        jsr wait_line_range_lo
        lda #$1B
        sta $D011

        lda #0
        sta v_frame
@res:   jsr sample_frame
        jsr is_in_step
        bne @res_miss
        ; Record first frame back in step
        lda v_resf
        cmp #$FF
        bne @res_nx
        lda v_frame
        sta v_resf
        sta SUM_BASE + 6
        jmp @res_nx
@res_miss:
        lda v_frame
        cmp #2                  ; allow frame 0 or 1 to resync
        bcc @res_nx
        lda v_resf
        cmp #$FF
        beq @not_res
        lda #5                  ; drifted after resuming!
        jsr log_sample_fail
        jmp @res_nx
@not_res:
        lda #4                  ; still not resumed after 2 frames
        jsr log_sample_fail
@res_nx:
        inc v_frame
        lda v_frame
        cmp #5
        bne @res

        ; If never resumed at all within 5 frames, ensure at least 1 failure
        lda v_resf
        cmp #$FF
        bne done
        lda #4
        sta log_id
        lda #$FF
        sta log_sub
        lda #0
        sta log_ctx
        lda #VAL1
        sta log_exp
        lda #0
        sta log_act
        sta log_ex0
        sta log_ex1
        sta log_det
        jsr log_fail

done:
        lda #$1B
        sta $D011
        jsr cl_clear_all
        jsr cl_wait_idle
        jsr finish_test
        cli
        rts

; sample_frame: clears targets at line 15..25, reads at line 75..85 (before L1),
; line 125..140 (after L1 before L2), and line 225..240 (after L2).
sample_frame:
        lda #15
        ldy #25
        jsr wait_line_range_lo
        lda #0
        sta TGT1
        sta TGT2

        lda #75
        ldy #85
        jsr wait_line_range_lo
        lda TGT1
        sta v_t1a
        lda TGT2
        sta v_t2a

        lda #125
        ldy #140
        jsr wait_line_range_lo
        lda TGT1
        sta v_t1b
        lda TGT2
        sta v_t2b

        lda #225
        ldy #240
        jsr wait_line_range_lo
        lda TGT1
        sta v_t1c
        lda TGT2
        sta v_t2c
        rts

; Returns Z=1 if all 3 sample points match exact line timing
is_in_step:
        lda v_t1a
        ora v_t2a
        bne @no
        lda v_t1b
        cmp #VAL1
        bne @no
        lda v_t2b
        bne @no
        lda v_t1c
        cmp #VAL1
        bne @no
        lda v_t2c
        cmp #VAL2
        bne @no
        lda #0
        rts
@no:    lda #1
        rts

log_sample_fail:
        sta log_id
        lda v_frame
        sta log_sub
        lda #0
        sta log_ctx
        lda #VAL1
        sta log_exp
        lda v_t1b
        sta log_act
        lda v_t2b
        sta log_ex0
        lda v_t1c
        sta log_ex1
        lda v_t2c
        sta log_det
        jmp log_fail

        .segment "CODE"
        .include "copper_common.inc"
