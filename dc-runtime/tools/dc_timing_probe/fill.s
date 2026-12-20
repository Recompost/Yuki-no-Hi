! ============================================================================
! Dreamcast test disc A: "PROBE TEST A FILL" (1ST_READ.BIN at 0x8C010000)
!
! Original work, MIT licence (part of illbleed-recomp).  build.py --fill.
!
! The smallest program that shows on screen whether our 1ST_READ.BIN runs at
! all.  It cannot fault: no stack, no exception vectors needed, only aligned
! 32-bit accesses to PVR registers, AICA's video-select register, PCTRA/PDTRA
! and VRAM, and jsr/rts to video_init.  The bootstrap leaves SR.BL = 1 (any
! exception would be a reset), which is left alone here.
!
!   1. DIAG_ENTRY: border BLUE, display un-blanked, framebuffer read off, so
!      the whole screen is blue on hardware.
!   2. video_init (dclib/video.s): cable detect, 640x480 RGB565 mode,
!      framebuffer cleared to black, display on.
!   3. Border GREEN and the whole framebuffer solid GREEN.
!   4. Loop forever.
!
! On the console: blue then green = our code ran and video works; blue only
! = it ran but video_init went wrong; neither (licence screen then reset) =
! our first instruction never ran.
! ============================================================================

    .include "dclib/hw.s"
    .include "dclib/macros.s"

    .org 0x8C010000
start:
    DIAG_ENTRY                  ! border blue, display on, framebuffer read off
    li      r5, 0x01000000      ! hold the blue screen a moment (~0.2-1 s)
hold:
    dt      r5
    bf      hold
    CALL    video_init
    li      r1, VO_BORDER
    li      r0, 0x00FF00        ! border green
    mov.l   r0, @r1
    li      r1, FB
    li      r2, 640 * 480 * 2 // 4
    li      r3, (C_GREEN << 16) | C_GREEN
fill:
    mov.l   r3, @r1
    dt      r2
    bf/s    fill
    add     #4, r1
forever:
    bra     forever
    nop
    .pool

    .include "dclib/video.s"
