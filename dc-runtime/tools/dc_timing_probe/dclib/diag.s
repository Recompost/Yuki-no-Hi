! ============================================================================
! dclib/diag.s - boot-stage colours and an exception screen for test discs
! Original work, MIT licence (illbleed-recomp, tools/dc_timing_probe).
! ============================================================================
! Needs: hw.s, macros.s, text.s, video.s.
!
! DIAG_ENTRY (macro, the first instructions of 1ST_READ.BIN): border blue,
!   display un-blanked, framebuffer read off (the whole screen shows the
!   border colour on hardware).  Uses r0-r1 only, no stack.
! diag_install: VBR = diag vectors, SR = 0x600000F0 (BL = 0, so an exception
!   reaches the handler instead of resetting the console).  Stage 1.
! diag_stage(r4 = stage): border colour for that stage and, once
!   diag_fb_ready has been called, the whole screen (stages below
!   DIAG_BAR_STAGE, each held for a moment) or a 16-line bar at the top.
! diag_fb_ready: the 640x480 RGB565 framebuffer is up (call after video_init).
! diag_where(r4 = a, r5 = b): two numbers shown on the exception screen
!   (the probe: pass, test).
!
! On any exception or interrupt: border red, registers saved at DIAG_SAVE
! (uncached), then, if the framebuffer is up, a red screen listing them;
! otherwise the framebuffer is switched off so the whole screen is red.
! The handler then calls diag_hook if a program has set it (a word, 0 by
! default), then halts (it never returns or resets).
! ----------------------------------------------------------------------------
    .equ DIAG_SAVE,   0xAC0BFE00   ! uncached: vector, EXPEVT, INTEVT, TEA, SPC, SSR, PR, R15, R8-R14
    .equ DIAG_STACK,  0x8C0E0000

! (DIAG_ENTRY and CRASHPOINT are in macros.s, which must come first.)

diag_install:
    li      r0, diag_v100 - 0x100
    ldc     r0, vbr
    li      r0, 0x600000F0
    ldc     r0, sr
    mov     #1, r4
    ! fall through
! diag_stage(r4 = stage 0..8)
diag_stage:
    li      r1, diag_info
    mov.l   r4, @r1
    li      r2, diag_rgb
    mov     r4, r0
    shll2   r0
    mov.l   @(r0,r2), r3
    li      r2, VO_BORDER
    mov.l   r3, @r2
    mov.l   @(12,r1), r0        ! framebuffer up?
    tst     r0, r0
    bt      dg_nofb
    li      r2, diag_565
    mov     r4, r0
    shll2   r0
    mov.l   @(r0,r2), r3
    li      r2, FB
    li      r5, 640 * 16 * 2 // 4   ! a 16-line bar from stage DIAG_BAR_STAGE on,
    li      r6, DIAG_BAR_STAGE      ! the whole screen before it
    cmp/hs  r6, r4
    bt      dg_fill
    li      r5, 640 * 480 * 2 // 4
dg_fill:
    mov.l   r3, @r2
    dt      r5
    bf/s    dg_fill
    add     #4, r2
dg_nofb:
    li      r6, DIAG_BAR_STAGE  ! early stages: hold the colour a moment, so a
    cmp/hs  r6, r4              ! later reset still shows how far it got
    bt      dg_done             ! (0.1-2 s depending on the caches)
    li      r5, 0x01000000
dg_hold:
    dt      r5
    bf      dg_hold
dg_done:
    rts
    nop
    .pool

diag_fb_ready:
    li      r1, diag_info
    mov     #1, r0
    rts
    mov.l   r0, @(12,r1)
    .pool

diag_where:
    li      r1, diag_info
    mov.l   r4, @(4,r1)
    rts
    mov.l   r5, @(8,r1)
    .pool

    .align 4
diag_info:
    .long 0, 0, 0, 0            ! stage, where a, where b, framebuffer up
! stage colours (the probe's stages): 0 entry blue, 1 VBR cyan, 2 video
! green, 3 caches magenta, 4 TMU yellow (2-4 fill the screen), 5 text orange,
! 6 pass A white, 7 pass B grey, 8 results black (5-8: 16-line bar at the
! top), exception red
    .equ DIAG_BAR_STAGE, 5
diag_rgb:
    .long 0x0000FF, 0x00FFFF, 0x00FF00, 0xFF00FF, 0xFFFF00, 0xFF8000
    .long 0xFFFFFF, 0x808080, 0x000000, 0xFF0000
diag_565:
    .long 0x001F001F, 0x07FF07FF, 0x07E007E0, 0xF81FF81F, 0xFFE0FFE0, 0xFC00FC00
    .long 0xFFFFFFFF, 0x84108410, 0x00000000, 0xF800F800

! ----------------------------------------------------------------------------
! Vectors: VBR + 0x100 (general), + 0x400 (TLB miss), + 0x600 (interrupt).
! Entered with SR.BL = 1, RB = 1 (r0-r7 are bank 1 here).
! ----------------------------------------------------------------------------
    .align 4
diag_v100:
    mov     #1, r0
    bra     diag_exc
    nop
    .space  0x300 - 6
diag_v400:
    mov     #4, r0
    bra     diag_exc
    nop
    .space  0x200 - 6
diag_v600:
    mov     #6, r0
    bra     diag_exc
    nop
    .assert diag_v400 - diag_v100 == 0x300
    .assert diag_v600 - diag_v100 == 0x500

diag_exc:
    li      r1, VO_BORDER
    li      r2, 0xFF0000
    mov.l   r2, @r1
    li      r1, DIAG_SAVE
    mov.l   r0, @r1
    li      r2, EXPEVT
    mov.l   @r2, r3
    mov.l   r3, @(4,r1)
    li      r2, INTEVT
    mov.l   @r2, r3
    mov.l   r3, @(8,r1)
    li      r2, TEA
    mov.l   @r2, r3
    mov.l   r3, @(12,r1)
    stc     spc, r3
    mov.l   r3, @(16,r1)
    stc     ssr, r3
    mov.l   r3, @(20,r1)
    sts     pr, r3
    mov.l   r3, @(24,r1)
    stc     sgr, r3
    mov.l   r3, @(28,r1)
    mov.l   r8, @(32,r1)
    mov.l   r9, @(36,r1)
    mov.l   r10, @(40,r1)
    mov.l   r11, @(44,r1)
    mov.l   r12, @(48,r1)
    mov.l   r13, @(52,r1)
    mov.l   r14, @(56,r1)
    li      r15, DIAG_STACK
    li      r1, diag_info
    mov.l   @(12,r1), r0
    tst     r0, r0
    bf      de_screen
    li      r1, FB_R_CTRL       ! no framebuffer of ours yet: read off (border
    mov.l   @r1, r0             ! colour on hardware), then try to set one up
    mov     #-2, r2
    and     r2, r0
    mov.l   r0, @r1
    CALL    video_init
    CALL    diag_fb_ready
de_screen:
    CALL    diag_screen
    li      r1, diag_hook       ! a program's own follow-up (probe 6: the
    mov.l   @r1, r0             ! exception data as a QR code); 0 = none
    tst     r0, r0
    bt      de_halt
    jsr     @r0
    nop
de_halt:
    bra     de_halt
    nop
    .pool
    .align 4
diag_hook:
    .long 0

! diag_screen: red framebuffer, one saved value per row (40 columns, row
! checksum in the last two columns as on the probe's pages).
diag_screen:
    ENTER
    li      r1, FB
    li      r2, 640 * 480 * 2 // 4
    li      r3, 0x78007800
dsc_fill:
    mov.l   r3, @r1
    dt      r2
    bf/s    dsc_fill
    add     #4, r1
    CALL    clear_line
    li      r4, str_exc
    li      r5, linebuf
    mov     #38, r6
    CALL    copy_n
    mov     #0, r4
    li      r5, C_YELLOW
    CALL    draw_line
    ! value rows: name (8 chars) + 8 hex digits
    mov     #0, r8              ! index
dsc_row:
    CALL    clear_line
    li      r4, diag_names
    mov     r8, r0
    shll2   r0
    shll    r0
    add     r0, r4
    li      r5, linebuf
    mov     #8, r6
    CALL    copy_n
    mov     r8, r0
    shll2   r0
    li      r1, diag_srcs
    mov.l   @(r0,r1), r1        ! address of the value
    mov.l   @r1, r4
    mov     #8, r5
    li      r6, linebuf + 8
    CALL    fmt_hex
    ! row 4 (SPC): also the opcode at SPC, if SPC is in main RAM
    mov     r8, r0
    cmp/eq  #4, r0
    bf      dsc_ck
    li      r1, DIAG_SAVE
    mov.l   @(16,r1), r4
    li      r2, 0x1F000001
    and     r4, r2
    li      r3, 0x0C000000
    cmp/eq  r3, r2              ! physical 0x0C000000-0x0CFFFFFE, even
    bf      dsc_ck
    li      r2, 0x00FFFFFE
    and     r2, r4
    li      r2, 0xAC000000
    or      r2, r4
    mov.w   @r4, r4
    extu.w  r4, r4
    mov     #4, r5
    li      r6, linebuf + 20
    CALL    fmt_hex
    li      r1, linebuf + 17
    mov     #79, r0             ! 'O'
    mov.b   r0, @r1
    mov     #80, r0             ! 'P'
    mov.b   r0, @(1,r1)
dsc_ck:
    li      r4, linebuf
    mov     #38, r5
    CALL    cksum
    mov     r0, r4
    mov     #2, r5
    li      r6, linebuf + 38
    CALL    fmt_hex
    mov     r8, r4
    add     #2, r4
    li      r5, C_WHITE
    CALL    draw_line
    add     #1, r8
    mov     r8, r0
    cmp/eq  #DIAG_ROWS, r0
    bf      dsc_row
    LEAVE
    .pool

    .equ DIAG_ROWS, 18
str_exc:    .ascii "EXCEPTION - PLEASE PHOTOGRAPH THIS    "
diag_names:
    .ascii "VECTOR  EXPEVT  INTEVT  TEA     SPC     SSR     PR      R15     "
    .ascii "R8      R9      R10     R11     R12     R13     R14     "
    .ascii "STAGE   WHERE A WHERE B "
    .align 4
diag_srcs:
    .long DIAG_SAVE + 0, DIAG_SAVE + 4, DIAG_SAVE + 8, DIAG_SAVE + 12
    .long DIAG_SAVE + 16, DIAG_SAVE + 20, DIAG_SAVE + 24, DIAG_SAVE + 28
    .long DIAG_SAVE + 32, DIAG_SAVE + 36, DIAG_SAVE + 40, DIAG_SAVE + 44
    .long DIAG_SAVE + 48, DIAG_SAVE + 52, DIAG_SAVE + 56
    .long diag_info + 0, diag_info + 4, diag_info + 8
