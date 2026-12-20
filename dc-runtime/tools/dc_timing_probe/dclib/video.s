! ============================================================================
! dclib/video.s - cable detection + 640x480 RGB565 video modes (KallistiOS values)
! Original work, MIT licence (illbleed-recomp, tools/dc_timing_probe).
! ============================================================================
! Needs: hw.s.  Register values follow KallistiOS (video.c vid_builtin[] /
! vid_set_mode_ex, BSD licence; see README.md).
!
! video_init: cable detect + 640x480 RGB565 mode, framebuffer at VRAM 0
! (FB = 0xA5000000), cleared to black.  Results in vid_info:
!   +0 cable (0 VGA, 2 RGB, 3 composite), +4 mode (0 VGA, 1 NTSC 480i,
!   2 PAL 480i), +8 SPG_CONTROL as the boot ROM left it (bit 7 = PAL).
! Clobbers r0-r7.
! ----------------------------------------------------------------------------
video_init:
    li      r1, 0xFF80002C      ! PCTRA
    mov.l   @r1, r0
    li      r2, 0xFFF0FFFF
    and     r2, r0
    li      r2, 0x000A0000
    or      r2, r0
    mov.l   r0, @r1
    mov.w   @(4,r1), r0         ! PDTRA
    shlr8   r0
    and     #3, r0
    mov     r0, r6              ! r6 = cable: 0 VGA, 2 RGB, 3 composite
    li      r1, PVR
    li      r0, 0xD0
    mov.l   @(r0,r1), r3        ! SPG_CONTROL as the boot ROM left it
    mov     #0, r7
    tst     r6, r6
    bt      vi_mode
    mov     #1, r7
    mov     r3, r0
    tst     #0x80, r0
    bt      vi_mode
    mov     #2, r7              ! r7 = mode: 0 VGA, 1 NTSC 480i, 2 PAL 480i
vi_mode:
    li      r2, vid_info
    mov.l   r6, @r2
    mov.l   r7, @(4,r2)
    mov.l   r3, @(8,r2)
    ! blank: VO_CONTROL |= 8, FB_R_CTRL &= ~1
    li      r0, 0xE8
    mov.l   @(r0,r1), r2
    mov     #8, r3
    or      r3, r2
    mov.l   r2, @(r0,r1)
    mov     #0x44, r0
    mov.l   @(r0,r1), r2
    mov     #-2, r3
    and     r3, r2
    mov.l   r2, @(r0,r1)
    mov     #0x40, r0           ! border colour black
    mov     #0, r2
    mov.l   r2, @(r0,r1)
    ! mode table
    li      r2, vtabs
    mov     r7, r0
    shll2   r0
    mov.l   @(r0,r2), r2
vi_tab:
    mov.l   @r2+, r0
    tst     r0, r0
    bt      vi_tab_done
    mov.l   @r2+, r3
    bra     vi_tab
    mov.l   r3, @(r0,r1)
vi_tab_done:
    li      r0, 0xE8            ! VO_CONTROL: no pixel doubling
    mov.l   @(r0,r1), r2
    li      r3, 0xFFFFFEFF
    and     r3, r2
    mov.l   r2, @(r0,r1)
    li      r4, 0xA0702C00      ! AICA video output select = cable
    mov.l   @r4, r2
    li      r3, 0xFFFFFCFF
    and     r3, r2
    mov     r6, r3
    shll8   r3
    or      r3, r2
    mov.l   r2, @r4
    li      r4, FB              ! clear the framebuffer
    li      r5, 640 * 480 * 2 // 4
    mov     #0, r2
vi_clr:
    mov.l   r2, @r4
    dt      r5
    bf/s    vi_clr
    add     #4, r4
    li      r0, 0xE8            ! unblank, display on
    mov.l   @(r0,r1), r2
    mov     #-9, r3
    and     r3, r2
    mov.l   r2, @(r0,r1)
    mov     #0x44, r0
    mov.l   @(r0,r1), r2
    mov     #1, r3
    or      r3, r2
    rts
    mov.l   r2, @(r0,r1)
    .pool

    .align 4
vtabs:
    .long vtab_vga, vtab_ntsc, vtab_pal
! (register offset from 0xA05F8000, value); KallistiOS vid_builtin[] modes
! DM_640x480_VGA, DM_640x480_NTSC_IL and DM_640x480_PAL_IL, PM_RGB565.
vtab_vga:
    .long 0x44, (1 << 23) | (1 << 2)                  ! FB_R_CTRL: 27 MHz clock, RGB565
    .long 0x48, 0x9                                   ! FB_W_CTRL: RGB565 + dither
    .long 0x4C, 160                                   ! FB_W_LINESTRIDE
    .long 0x5C, 319 | (479 << 10) | (1 << 20)         ! FB_R_SIZE
    .long 0xCC, (21 << 16) | (260 << 1)               ! SPG_VBLANK_INT
    .long 0xD0, 0x100                                 ! SPG_CONTROL
    .long 0xD4, (126 << 16) | 837                     ! SPG_HBLANK
    .long 0xDC, (36 << 16) | 516                      ! SPG_VBLANK
    .long 0xD8, (524 << 16) | 857                     ! SPG_LOAD
    .long 0xEC, 172                                   ! VO_STARTX
    .long 0xF0, (40 << 16) | 40                       ! VO_STARTY
    .long 0x50, 0                                     ! FB_R_SOF1
    .long 0x54, 1280                                  ! FB_R_SOF2
    .long 0, 0
vtab_ntsc:
    .long 0x44, (1 << 2)
    .long 0x48, 0x9
    .long 0x4C, 160
    .long 0x5C, 319 | (239 << 10) | (321 << 20)
    .long 0xCC, (21 << 16) | 260
    .long 0xD0, 0x150                                 ! interlace + NTSC
    .long 0xD4, (126 << 16) | 837
    .long 0xDC, (36 << 16) | 516
    .long 0xD8, (524 << 16) | 857
    .long 0xEC, 164
    .long 0xF0, (18 << 16) | 18
    .long 0x50, 0
    .long 0x54, 1280
    .long 0, 0
vtab_pal:
    .long 0x44, (1 << 2)
    .long 0x48, 0x9
    .long 0x4C, 160
    .long 0x5C, 319 | (239 << 10) | (321 << 20)
    .long 0xCC, (21 << 16) | 260
    .long 0xD0, 0x190                                 ! interlace + PAL
    .long 0xD4, (141 << 16) | 843
    .long 0xDC, (44 << 16) | 620
    .long 0xD8, (624 << 16) | 863
    .long 0xEC, 174
    .long 0xF0, (46 << 16) | 45
    .long 0x50, 0
    .long 0x54, 1280
    .long 0, 0
vid_info:
    .long 0, 0, 0
