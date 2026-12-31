; SPDX-License-Identifier: GPL-3.0-or-later
; "Rapid ascent": three ascending octave-spaced metallic strikes, at 0, 120 and 220 ms (PAL SID clock).
; Played by the real 6510 while the Pico is already waiting for the bootstrap: main_active.cpp allows time for it.
; IRQs are off, I/O is visible and FD15 has restored the KERNAL vectors.
; It returns at the third strike, which rings through the Pico's RAM test and key scan: no voice has any sustain, so all
; are silent by themselves. bootFinishChecks() clears the SID before the menu or any program starts.
SID = $D400

sidJingle:
    jsr rapid_start
@tick:
    ldx #16                     ; 20 ms
    ldy #81
@wait:
    dey
    bne @wait
    dex
    bne @wait
    jsr rapid_tick
    lda rapid_frame
    cmp #$0B                    ; the third strike
    bne @tick
    rts

; -----------------------------------------------------
; Initialise sound
; -----------------------------------------------------

rapid_start:
    lda #$00
    ldx #$18

rapid_clear:
    sta SID,x
    dex
    bpl rapid_clear

    lda #$0F
    sta SID+$18         ; Master volume

    ; Voice 1: metallic pulse / modulation source

    lda #$85
    sta SID+$02
    lda #$03
    sta SID+$03         ; Pulse width ~22%

    lda #$02
    sta SID+$05         ; Fast attack, short decay
    lda #$02
    sta SID+$06         ; Zero sustain

    ; Voice 2: ring-modulated triangle

    lda #$06
    sta SID+$0C         ; Fast attack, metallic decay
    lda #$04
    sta SID+$0D         ; Zero sustain

    ; Voice 3: resonant triangle

    lda #$08
    sta SID+$13         ; Longer decay
    lda #$06
    sta SID+$14         ; Zero sustain

    lda #$00
    sta rapid_frame

    ldx #$00
    jmp rapid_strike

; -----------------------------------------------------
; Call once per PAL frame (50 Hz)
; -----------------------------------------------------

rapid_tick:
    inc rapid_frame
    lda rapid_frame

    cmp #$05            ; 100 ms: release strike 1
    beq rapid_release

    cmp #$06            ; 120 ms: strike 2
    beq rapid_second

    cmp #$0A            ; 200 ms: release strike 2
    beq rapid_release

    cmp #$0B            ; 220 ms: strike 3
    beq rapid_third

rapid_done:
    rts

rapid_second:
    ldx #$01
    jmp rapid_strike

rapid_third:
    ldx #$02
    jmp rapid_strike

; -----------------------------------------------------
; Release metallic voices before retriggering.
; Leave voice 3's resonant envelope running.
; -----------------------------------------------------

rapid_release:
    lda #$40
    sta SID+$04

    lda #$14
    sta SID+$0B
    rts

; -----------------------------------------------------
; Play strike X (0, 1 or 2)
; -----------------------------------------------------

rapid_strike:

    ; Voice 1 - fundamental x 8

    lda rapid_v1_lo,x
    sta SID+$00
    lda rapid_v1_hi,x
    sta SID+$01

    ; Voice 2 - fundamental x 5

    lda rapid_v2_lo,x
    sta SID+$07
    lda rapid_v2_hi,x
    sta SID+$08

    ; Voice 3 - fundamental x 2

    lda rapid_v3_lo,x
    sta SID+$0E
    lda rapid_v3_hi,x
    sta SID+$0F

    ; Trigger pulse oscillator

    lda #$41
    sta SID+$04

    ; Triangle + ring modulation + gate
    ; Voice 2 is modulated by voice 1.

    lda #$15
    sta SID+$0B

    ; Trigger resonant triangle.
    ; Subsequent strikes preserve its envelope.

    lda #$11
    sta SID+$12

    rts

; -----------------------------------------------------
; PAL frequency tables
;
; FREQ = round(Hz * 16777216 / 985248)
;
; Base frequencies:
; 82.407 Hz, 164.814 Hz, 329.628 Hz
; -----------------------------------------------------

rapid_v1_lo:
    .byte $DA,$B4,$68
rapid_v1_hi:
    .byte $2B,$57,$AF

rapid_v2_lo:
    .byte $68,$D1,$A1
rapid_v2_hi:
    .byte $1B,$36,$6D

rapid_v3_lo:
    .byte $F7,$ED,$DA
rapid_v3_hi:
    .byte $0A,$15,$2B

; Playback state

rapid_frame:
    .byte $00
