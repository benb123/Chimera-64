; SPDX-License-Identifier: GPL-3.0-or-later
; t5_copper_w80_skip.s - T5: Copper v2 skipped writes while 80 columns show
;
; Spec (README.md, "Copper: what a program sees", "With the 80 column screen showing"):
;   - Entries for these are skipped while 80 columns show:
;       * cycles 32-57 of every line
;       * cycle 5 and 12-14 of lines 50-250
;       * registers $D011, $D016, $D018, $D021
;       * sprites 1-4's own registers ($D002-$D009 positions, $D028-$D02B colours)
;   - $D015, $D010, $D017, $D01B, $D01C, $D01D: entry's mask first, then bits 1-4 replaced by the board's.
;   - $D020 and sprites 0, 5, 6 and 7 are free.
;
; Ambiguity noted for handover (NOT guessed from firmware):
;   - README says "entries for them are skipped" for cycles 32-57 and cycle 5/12-14 (lines 50-250), while
;     TEST_AGENT_BRIEF.md T5 says "and RAM entries at the same places. Pass: ... RAM entries are still written."
;     This test checks BOTH separately:
;       * RAM targets at FREE cycles (check_id 4) MUST be written.
;       * RAM targets at SKIPPED cycles (check_id 5) are checked for being written — if the board skips them
;         per README wording, check_id 5 will flag them clearly in the log without hiding VIC-reg results.
;
; Board settings: 6510:1 (1MHz), 80 columns ON (!w80 boot on), no cart.
; Note: this test leaves the copper list LIVE on exit so tools/t5_run.py can read '!copper api' and verify
; the skipped counter is non-zero. Run tools/t5_run.py (or clear the list afterwards).
;
; Build:
;   sh src/tests/C64/copper/build.sh
; Run:
;   python3 tools/t5_run.py
;   (or standalone: python3 tools/c64term.py load src/tests/C64/copper/t5_copper_w80_skip.prg --run --exit 30
;    then check '!copper api' for skipped > 0)
; Expected time: ~2 seconds.
;
; Result at $D7FF: $00 pass, $FF fail.
; Summary at $4100: +0 magic ($A5 done), +1/+2 fail count, +3 log count, +4 overflow, +5 unlock status,
;                   +6 VIC-reg failures, +7 free-RAM failures, +8 skipped-cycle-RAM failures, +9 shared-mask failures.
; Failure log at $4200 (8 bytes/record):
;   +0 check_id:
;       1 = unlock/version != $82
;       2 = owned VIC register changed by copper ($D011/$D016/$D018/$D021/spr1-4)
;       3 = shared sprite register ($D015/$D010/$D017/$D01B/$D01C/$D01D) bits 1-4 changed
;       4 = RAM entry at FREE cycle NOT written
;       5 = RAM entry at SKIPPED cycle NOT written
;       6 = copper queue refused/timed out when installing test list
;   +1 frame index (0..9)
;   +2 register/target index
;   +3 expected value
;   +4 actual value
;   +5 extra0
;   +6 extra1
;   +7 detail

        .include "copper_defs.inc"

NUM_FRAMES = 10

; RAM targets ($4000-$400F)
TGT_FREE_1  = TGT_BASE + 0      ; line 100, cyc 10 (free) -> $A1
TGT_FREE_2  = TGT_BASE + 1      ; line 100, cyc 20 (free) -> $A2
TGT_SKIP_32 = TGT_BASE + 2      ; line 100, cyc 32 (skipped cycle range 32-57) -> $B1
TGT_SKIP_45 = TGT_BASE + 3      ; line 100, cyc 45 (skipped cycle range 32-57) -> $B2
TGT_SKIP_57 = TGT_BASE + 4      ; line 100, cyc 57 (skipped cycle range 32-57) -> $B3
TGT_SKIP_5  = TGT_BASE + 5      ; line 150, cyc 5  (skipped cycle 5, lines 50-250) -> $B4
TGT_SKIP_12 = TGT_BASE + 6      ; line 150, cyc 12 (skipped cycle 12-14, lines 50-250) -> $B5
TGT_SKIP_14 = TGT_BASE + 7      ; line 150, cyc 14 (skipped cycle 12-14, lines 50-250) -> $B6
TGT_SKIP_OUT= TGT_BASE + 8      ; line 20,  cyc 40 (skipped cycle 32-57 outside 50-250) -> $B7
TGT_SKIP_280= TGT_BASE + 9      ; line 280, cyc 50 (skipped cycle 32-57 outside 50-250) -> $B8

NUM_VIC_OWN = 16                ; $D011,$D016,$D018,$D021,$D002-$D009,$D028-$D02B
NUM_SHARED  = 6                 ; $D015,$D010,$D017,$D01B,$D01C,$D01D

snap_vic    = $4150             ; 16 bytes
snap_shr    = $4160             ; 6 bytes
v_frame     = $4170
v_idx       = $4171
v_stat      = $4172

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

        ; Snapshot owned VIC regs and shared sprite regs at line 88..96 (consistent line)
        lda #88
        ldy #96
        jsr wait_line_range_lo
        jsr snapshot_regs

        ; Install all test entries:
        ;   1. Owned VIC registers at FREE cycles (trying to write snapshot ^ mask)
        ldx #0
@iv:    stx v_idx
        lda #0
        sta ed_lhi
        ; Space writes across free cycles (lines 70 + x, cycle 10 -> no group crowding)
        txa
        clc
        adc #70
        sta ed_llo
        lda #10
        sta ed_cyc
        lda vic_own_lo,x
        sta ed_alo
        lda vic_own_hi,x
        sta ed_ahi
        lda snap_vic,x
        eor vic_xor,x
        sta ed_val
        lda vic_msk,x
        sta ed_msk
        lda #0
        sta ed_op
        jsr cl_send
        ldx v_idx
        inx
        cpx #NUM_VIC_OWN
        bne @iv

        ;   2. Shared sprite regs: try to flip bits 1-4 (value = snap ^ $1E, mask = $1E)
        ldx #0
@is:    stx v_idx
        txa
        clc
        adc #110
        sta ed_llo
        lda #0
        sta ed_lhi
        lda #10
        sta ed_cyc
        lda shr_lo,x
        sta ed_alo
        lda shr_hi,x
        sta ed_ahi
        lda snap_shr,x
        eor #$1E
        sta ed_val
        lda #$1E
        sta ed_msk
        lda #0
        sta ed_op
        jsr cl_send
        ldx v_idx
        inx
        cpx #NUM_SHARED
        bne @is

        ;   3. RAM entries (free + skipped cycles)
        ldx #0
@ir:    ldy #0
@irb:   lda ram_entries,x
        sta ed_buf,y
        inx
        iny
        cpy #8
        bne @irb
        stx v_idx
        jsr cl_send
        ldx v_idx
        cpx #NUM_RAM * 8
        bne @ir

        ; Wait for queue to drain and verify no refusal
        jsr cl_wait_idle_keep_b5
        sta v_stat
        bcc @q_ok
        lda #6
        sta log_id
        lda #0
        sta log_sub
        sta log_ctx
        sta log_exp
        lda v_stat
        sta log_act
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail
        jmp done
@q_ok:  lda v_stat
        and #$20
        beq @start_obs
        lda #6
        sta log_id
        lda #1
        sta log_sub
        lda #0
        sta log_ctx
        sta log_exp
        lda v_stat
        sta log_act
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail

@start_obs:
        ; Warm up 2 frames so all edits are live
        jsr wait_next_frame
        jsr wait_next_frame

        ; Observe NUM_FRAMES frames
        lda #0
        sta v_frame
@flp:
        ; Clear all RAM targets at line 5..12 (before line 20)
        lda #5
        ldy #12
        jsr wait_line_range_lo
        ldx #NUM_RAM-1
        lda #0
@ct:    sta TGT_BASE,x
        dex
        bpl @ct

        ; Wait past line 88..96 (after owned VIC reg writes on lines 70..85)
        lda #88
        ldy #96
        jsr wait_line_range_lo
        jsr check_vic_owned

        ; Wait past line 120..135 (after shared sprite regs on lines 110..115)
        lda #120
        ldy #135
        jsr wait_line_range_lo
        jsr check_shared_regs

        ; Wait past line 280 (line 290..293, 9-bit PAL raster)
        lda #<290
        ldy #>290
        jsr wait_raster_eq
        jsr check_ram_targets

        inc v_frame
        lda v_frame
        cmp #NUM_FRAMES
        bne @flp

done:
        ; Leave copper list LIVE so tools/t5_run.py can inspect '!copper api' skipped counter!
        jsr finish_test
        cli
        rts

snapshot_regs:
        ldx #0
@sv:    lda vic_own_lo,x
        sta zp_ptr
        lda vic_own_hi,x
        sta zp_ptr+1
        ldy #0
        lda (zp_ptr),y
        and vic_msk,x
        sta snap_vic,x
        inx
        cpx #NUM_VIC_OWN
        bne @sv
        ldx #0
@ss:    lda shr_lo,x
        sta zp_ptr
        lda shr_hi,x
        sta zp_ptr+1
        ldy #0
        lda (zp_ptr),y
        and #$1E
        sta snap_shr,x
        inx
        cpx #NUM_SHARED
        bne @ss
        rts

check_vic_owned:
        ldx #0
@lp:    lda vic_own_lo,x
        sta zp_ptr
        lda vic_own_hi,x
        sta zp_ptr+1
        ldy #0
        lda (zp_ptr),y
        and vic_msk,x
        cmp snap_vic,x
        beq @nx
        sta zp_t0
        stx v_idx
        lda #2
        sta log_id
        lda v_frame
        sta log_sub
        stx log_ctx
        lda snap_vic,x
        sta log_exp
        lda zp_t0
        sta log_act
        lda #0
        sta log_ex0
        sta log_ex1
        sta log_det
        jsr log_fail
        inc SUM_BASE + 6
        ldx v_idx
@nx:    inx
        cpx #NUM_VIC_OWN
        bne @lp
        rts

check_shared_regs:
        ldx #0
@lp:    lda shr_lo,x
        sta zp_ptr
        lda shr_hi,x
        sta zp_ptr+1
        ldy #0
        lda (zp_ptr),y
        and #$1E
        cmp snap_shr,x
        beq @nx
        sta zp_t0
        stx v_idx
        lda #3
        sta log_id
        lda v_frame
        sta log_sub
        stx log_ctx
        lda snap_shr,x
        sta log_exp
        lda zp_t0
        sta log_act
        lda #0
        sta log_ex0
        sta log_ex1
        sta log_det
        jsr log_fail
        inc SUM_BASE + 9
        ldx v_idx
@nx:    inx
        cpx #NUM_SHARED
        bne @lp
        rts

check_ram_targets:
        ldx #0
@lp:    lda TGT_BASE,x
        cmp ram_want,x
        beq @nx
        sta zp_t0
        stx v_idx
        lda ram_chk_id,x
        sta log_id
        lda v_frame
        sta log_sub
        stx log_ctx
        lda ram_want,x
        sta log_exp
        lda zp_t0
        sta log_act
        lda #0
        sta log_ex0
        sta log_ex1
        sta log_det
        jsr log_fail
        ldx v_idx
        lda ram_chk_id,x
        cmp #4
        bne @sc
        inc SUM_BASE + 7
        jmp @nx
@sc:    inc SUM_BASE + 8
@nx:    inx
        cpx #NUM_RAM
        bne @lp
        rts

wait_next_frame:
        lda #5
        ldy #12
        jsr wait_line_range_lo
        lda #200
        ldy #220
        jmp wait_line_range_lo

; Owned VIC registers: $D011, $D016, $D018, $D021, $D002-$D009 (spr 1-4 X/Y), $D028-$D02B (spr 1-4 col)
vic_own_lo:
        .byte <$D011,<$D016,<$D018,<$D021
        .byte <$D002,<$D003,<$D004,<$D005,<$D006,<$D007,<$D008,<$D009
        .byte <$D028,<$D029,<$D02A,<$D02B
vic_own_hi:
        .byte >$D011,>$D016,>$D018,>$D021
        .byte >$D002,>$D003,>$D004,>$D005,>$D006,>$D007,>$D008,>$D009
        .byte >$D028,>$D029,>$D02A,>$D02B
; Mask off raster bit 8 on $D011, unused upper bits on $D021/$D028-$D02B
vic_msk:
        .byte $7F,$FF,$FF,$0F
        .byte $FF,$FF,$FF,$FF,$FF,$FF,$FF,$FF
        .byte $0F,$0F,$0F,$0F
vic_xor:
        .byte $10,$10,$02,$07
        .byte $20,$20,$20,$20,$20,$20,$20,$20
        .byte $05,$05,$05,$05

; Shared sprite registers (bits 1-4 belong to 80-col mode)
shr_lo: .byte <$D015,<$D010,<$D017,<$D01B,<$D01C,<$D01D
shr_hi: .byte >$D015,>$D010,>$D017,>$D01B,>$D01C,>$D01D

NUM_RAM = 10
ram_entries:
        ; Free cycles (check_id 4)
        .byte <100, >100, 10, <TGT_FREE_1,   >TGT_FREE_1,   $A1, $FF, 0
        .byte <100, >100, 20, <TGT_FREE_2,   >TGT_FREE_2,   $A2, $FF, 0
        ; Skipped cycle ranges (check_id 5)
        .byte <100, >100, 32, <TGT_SKIP_32,  >TGT_SKIP_32,  $B1, $FF, 0
        .byte <100, >100, 45, <TGT_SKIP_45,  >TGT_SKIP_45,  $B2, $FF, 0
        .byte <100, >100, 57, <TGT_SKIP_57,  >TGT_SKIP_57,  $B3, $FF, 0
        .byte <150, >150, 5,  <TGT_SKIP_5,   >TGT_SKIP_5,   $B4, $FF, 0
        .byte <150, >150, 12, <TGT_SKIP_12,  >TGT_SKIP_12,  $B5, $FF, 0
        .byte <150, >150, 14, <TGT_SKIP_14,  >TGT_SKIP_14,  $B6, $FF, 0
        .byte <20,  >20,  40, <TGT_SKIP_OUT, >TGT_SKIP_OUT, $B7, $FF, 0
        .byte <280, >280, 50, <TGT_SKIP_280, >TGT_SKIP_280, $B8, $FF, 0

ram_want:
        .byte $A1,$A2,$B1,$B2,$B3,$B4,$B5,$B6,$B7,$B8
ram_chk_id:
        .byte 4,4,5,5,5,5,5,5,5,5

        .segment "CODE"
        .include "copper_common.inc"
