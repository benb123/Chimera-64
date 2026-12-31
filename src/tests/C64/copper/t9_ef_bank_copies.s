; SPDX-License-Identifier: GPL-3.0-or-later
; t9_ef_bank_copies.s - T9: EasyFlash bank copies (banks 1-7) under 80 columns + line 47 copper write
;
; Guards: commit d4139d9 (EasyFlash bank copies under 80 columns).
; Spec caveat (README.md, feature table):
;   - README notes that 3 EasyFlash banks are cached in SRAM at a time; a switch to another bank copies it
;     in (~1ms, the CPU waits), and "with the 80 columns or the copper that frame may lose a copper write
;     or a line of the display".
;   - TEST_AGENT_BRIEF.md T9 asks to switch among all 7 banks for 10s with 80 columns on and check:
;       * 0 display restarts (!w80: "(0 restarted)")
;       * no frame of badlines (the planned line 47 copper write made every frame).
;
; What it does:
;   - Runs from $0801 (below $8000 EasyFlash window and well below $C000 80-col area).
;   - Unlocks copper, adds one entry at line 47, cycle 10 -> TGT ($4000) = $C3.
;   - Maps EasyFlash 16K ($DE02 = $07) and continuously cycles banks 1..7 ($DE00), reading $8000 each
;     switch so the board fetches from the selected bank, for 500 PAL frames (~10s).
;   - On every frame: clears TGT before line 47 (at lines 0..30), keeps switching banks, checks TGT == $C3
;     after line 47 (at lines 60..150). Records total frames, line 47 misses, and first 255 missed frames.
;   - On exit: disables cart mapping ($DE02 = $04), clears copper list, writes $D7FF ($00 if 0 misses,
;     else $FF). Host script tools/t9_run.py checks !w80 for "(0 restarted)".
;
; Board settings: 6510:1 (or 65816:1 / turbo), 80 columns ON (!w80 boot on), EasyFlash 8-bank cart
;                 (e.g. slot 23 eftest.crt, after it finishes to READY).
; Build:
;   sh src/tests/C64/copper/build.sh
; Run:
;   python3 tools/t9_run.py
; Expected time: ~10-12 seconds.
;
; Result at $D7FF: $00 pass (0 line-47 misses), $FF fail.
; Summary at $4100: +0 magic ($A5 done), +1/+2 fail count (line 47 misses), +3 log count, +4 overflow,
;                   +5/+6 frames checked (lo/hi), +7/+8 total bank switches (lo/hi), +9 unlock status.
; Failure log at $4200 (8 bytes/record):
;   +0 check_id (1=unlock fail, 2=line 47 write missed)
;   +1 frame lo
;   +2 frame hi
;   +3 expected ($C3)
;   +4 actual TGT
;   +5 bank at check time
;   +6 extra0 (0)
;   +7 extra1 (0)

        .include "copper_defs.inc"

TGT       = TGT_BASE + 0        ; $4000
MARK      = $C3
NUM_FRAMES = 500                ; ~10s PAL

v_flo     = $4140
v_fhi     = $4141
v_bank    = $4142
v_swlo    = $4143
v_swhi    = $4144
v_dummy   = $4145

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
        sta SUM_BASE + 9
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
        lda SUM_BASE + 9
        sta log_act
        jsr log_fail
        jmp done

@ver_ok:
        jsr cl_clear_all
        jsr cl_wait_idle

        ; Install line 47, cycle 10 -> TGT = $C3
        lda #47
        sta ed_llo
        lda #0
        sta ed_lhi
        lda #10
        sta ed_cyc
        lda #<TGT
        sta ed_alo
        lda #>TGT
        sta ed_ahi
        lda #MARK
        sta ed_val
        lda #$FF
        sta ed_msk
        lda #0
        sta ed_op
        jsr cl_send
        jsr cl_wait_idle

        ; Wait 2 warm-up frames
        jsr wait_after_47
        jsr wait_before_47

        ; Enable EasyFlash 16K mode (ROML $8000, ROMH $A000)
        lda #1
        sta v_bank
        sta EF_BANK
        lda #$07
        sta EF_CTRL

        lda #0
        sta v_flo
        sta v_fhi
        sta v_swlo
        sta v_swhi

@flp:
        ; 1. Wait until lines 0..30, switching banks while polling
        jsr wait_before_47_sw
        lda #0
        sta TGT

        ; 2. Wait until lines 60..150, switching banks continuously across line 47!
        jsr wait_after_47_sw

        ; 3. Check line 47 write happened
        lda TGT
        cmp #MARK
        beq @hit
        sta zp_t0
        lda #2
        sta log_id
        lda v_flo
        sta log_sub
        lda v_fhi
        sta log_ctx
        lda #MARK
        sta log_exp
        lda zp_t0
        sta log_act
        lda v_bank
        sta log_ex0
        lda #0
        sta log_ex1
        sta log_det
        jsr log_fail
@hit:
        inc v_flo
        bne @nf
        inc v_fhi
@nf:
        ; Stop after NUM_FRAMES (500 = $01F4)
        lda v_fhi
        cmp #>NUM_FRAMES
        bcc @flp
        lda v_flo
        cmp #<NUM_FRAMES
        bcc @flp

        ; Save counters
        lda v_flo
        sta SUM_BASE + 5
        lda v_fhi
        sta SUM_BASE + 6
        lda v_swlo
        sta SUM_BASE + 7
        lda v_swhi
        sta SUM_BASE + 8

done:
        ; Turn EasyFlash mapping off so BASIC ROM is restored
        lda #$04
        sta EF_CTRL
        jsr cl_clear_all
        jsr cl_wait_idle
        jsr finish_test
        cli
        rts

; Switch to next bank 1..7 and read $8000 + $A000 to ensure bank is accessed
switch_next_bank:
        inc v_bank
        lda v_bank
        cmp #8
        bcc @ok
        lda #1
        sta v_bank
@ok:    sta EF_BANK
        lda $8000
        eor $A000
        sta v_dummy
        inc v_swlo
        bne @rts
        inc v_swhi
@rts:   rts

wait_before_47:
        lda #15
        ldy #25
        jmp wait_line_range_lo

wait_after_47:
        lda #60
        ldy #80
        jmp wait_line_range_lo

; A bank copy can stall the CPU for about 16 PAL lines. Both windows
; must be wider than the stall or we may silently miss an entire frame.
wait_before_47_sw:
        jsr switch_next_bank
        jsr read_raster
        cpy #0
        bne wait_before_47_sw
        cmp #31
        bcs wait_before_47_sw
        rts

wait_after_47_sw:
        jsr switch_next_bank
        jsr read_raster
        cpy #0
        bne wait_after_47_sw
        cmp #60
        bcc wait_after_47_sw
        cmp #151
        bcs wait_after_47_sw
        rts

        .segment "CODE"
        .include "copper_common.inc"
