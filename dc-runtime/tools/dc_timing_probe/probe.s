! ============================================================================
! Dreamcast SH-4 timing probe (1ST_READ.BIN, loaded and entered at 0x8C010000)
!
! Original work, MIT licence (part of illbleed-recomp).  Assemble with
! sh4asm.py (build.py does everything).
!
! What it does:
!   0. Entered by the IP.BIN bootstrap at 0xAC010000 with SR.BL = 1, a dead
!      VBR and the caches off (dclib/hw.s).  Stage colours and an exception
!      screen (dclib/diag.s) report how far it got.
!   1. VBR = own vectors, SR = 0x600000F0 (privileged, BL = 0, interrupts
!      masked), FPSCR = 0x00040000, stack at 0x8C0F0000.
!   2. CCR = 0x0909 (from P2): IC + OC on and invalidated, P1 write-through
!      (CB = 0), P0/U0/P3 copy-back (WT = 0), OC index/RAM modes off.
!   3. Video: cable from PCTRA/PDTRA bits 8-9 (as KallistiOS
!      vid_check_cable); VGA -> 640x480 progressive, otherwise 640x480
!      interlaced, PAL if the boot ROM left SPG_CONTROL in PAL mode, else
!      NTSC.  Register values are KallistiOS's (video.c vid_builtin[],
!      vid_set_mode_ex; BSD licence, see README.md).  RGB565 framebuffer at
!      VRAM 0 (32-bit area 0xA5000000).
!   4. TMU0: TPSC = 0 (Pphi/4 = 12.5 MHz), no interrupt, TCOR0 = TCNT0 =
!      0xFFFFFFFF, free-running down-counter.  1 tick = 16 CPU cycles.
!   5. Vblank check: ISTNRM bit 3 (vblank-in) polled for 120 fields, timed
!      with TMU0.
!   6. Pass A (CCR 0x0909) and pass B (CCR 0x0009: instruction cache off,
!      N/4 iterations): every kernel 7 times, min and median kept.
!   7. Results pages, switching every PAGE_FIELDS fields.
!
! Results are also left in RAM (INFO / RESULTS below) for emulator harnesses.
! ============================================================================

    .equ STACK_TOP,   0x8C0F0000
    .equ INFO,        0x8C0BFF00   ! +0 magic, +4 vbl ticks, +8 vbl fields, +12 cable,
                                   ! +16 mode, +20 ntests, +24 SPG_CONTROL at entry,
                                   ! +28 pages drawn, +32 version, +36/+40 CCR read
                                   ! back in pass A/B (ICI/OCI read as 0 on hardware)
    .equ RESULTS,     0x8C0C0000   ! [pass][test] x {min ticks, med ticks, min cyc*100, med cyc*100}
    .equ MAGIC_RUN,   0x204E5552   ! "RUN "
    .equ MAGIC_DONE,  0x454E4F44   ! "DONE"
    .equ VERSION,     0x0102       ! V1.002: openMenu disc layout (V1.001: stage colours, exception screen, SR.BL = 0)
    .equ SAFE,        0            ! -D SAFE=1: never write CCR (caches stay as the
                                   ! bootstrap left them: off), skip store-queue tests
    .equ CRASH_AT,    0            ! -D CRASH_AT=n: trapa at stage n (tests the handler)

    .equ BUF_HIT,     0x8C100000   ! 4 KB, cache-resident load/memcpy source
    .equ BUF_HIT2E,   0x8C103000   ! end of the 4 KB memcpy destination (pre-decrement)
    .equ BUF_HITP0,   0x0C104000   ! 4 KB copy-back store target (P0)
    .equ BUF_BIG,     0x8C200000   ! 4 MB streaming region
    .equ BUF_BIG2,    0x8C600000   ! 2 MB streaming region

    .equ TEXT_X0,     80           ! text area origin (pixels): 40 cols x 12 px = 480 px
    .equ TEXT_Y0,     32           ! 25 rows x 16 px = 400 px
    .equ ROWS_PER_PAGE, 20

    .equ CCR_A,       0x0909
    .equ CCR_B,       0x0009
    .equ NRUNS,       7
    .equ VBL_FIELDS,  120
    .equ PAGE_FIELDS, 420
    .equ FIRST_TEST,  0            ! debugging: build.py -D FIRST_TEST=n skips tests

    .equ NTESTS,      (tests_end - tests) // 24
    .equ NPAGES,      2 * ((NTESTS + ROWS_PER_PAGE - 1) // ROWS_PER_PAGE)

    .include "dclib/hw.s"
    .include "dclib/macros.s"

    .org 0x8C010000
start:
    DIAG_ENTRY                  ! stage 0: border blue, framebuffer read off
    li      r15, STACK_TOP
    CALL    diag_install        ! stage 1: VBR, SR = 0x600000F0 (BL = 0)
    CRASHPOINT 1
    li      r0, 0x00040000
    lds     r0, fpscr
    li      r1, ccr_disabled
    li      r0, SAFE
    mov.l   r0, @r1
    li      r1, INFO
    li      r0, MAGIC_RUN
    mov.l   r0, @r1
    mov     #0, r0
    mov.l   r0, @(4,r1)
    mov.l   r0, @(8,r1)
    mov.l   r0, @(28,r1)
    li      r0, VERSION
    mov.l   r0, @(32,r1)
    li      r0, NTESTS
    mov.l   r0, @(20,r1)

    CALL    video_init
    CALL    diag_fb_ready
    mov     #2, r4
    CALL    diag_stage          ! stage 2: video mode set (screen green)
    CRASHPOINT 2
    li      r4, CCR_A
    CALL    ccr_set + P2OFS
    mov     #3, r4
    CALL    diag_stage          ! stage 3: caches on (screen magenta)
    CRASHPOINT 3
    li      r1, vid_info
    li      r2, INFO
    mov.l   @r1, r0
    mov.l   r0, @(12,r2)        ! cable
    mov.l   @(4,r1), r0
    mov.l   r0, @(16,r2)        ! mode
    mov.l   @(8,r1), r0
    mov.l   r0, @(24,r2)        ! SPG_CONTROL at entry
    CALL    tmu_init
    mov     #4, r4
    CALL    diag_stage          ! stage 4: TMU running
    CRASHPOINT 4
    CALL    boot_screen
    mov     #5, r4
    CALL    diag_stage          ! stage 5: text drawn
    CRASHPOINT 5
    CALL    vbl_check

    mov     #0, r4
    CALL    run_pass            ! stage 6
    mov     #1, r4
    CALL    run_pass            ! stage 7

    li      r4, CCR_A
    CALL    ccr_set + P2OFS
    li      r1, INFO
    li      r0, MAGIC_DONE
    mov.l   r0, @r1
    mov     #8, r4
    CALL    diag_stage          ! stage 8: results
    CALL    display_loop
hang:
    bra     hang
    nop
    .pool

    .include "dclib/sys.s"
    .include "dclib/video.s"
    .include "dclib/text.s"
    .include "dclib/diag.s"

! ----------------------------------------------------------------------------
! vbl_check: TMU0 ticks over VBL_FIELDS vblanks -> INFO+4 (ticks), INFO+8
! (fields counted; < VBL_FIELDS means no vblank seen)
! ----------------------------------------------------------------------------
vbl_check:
    ENTER
    li      r0, ISTNRM
    mov     #8, r1
    mov.l   r1, @r0
    mov     #0, r9
    mov     #0, r8
    CALL    wait_vbl
    bt      vc_store
    li      r0, TCNT0
    mov.l   @r0, r8
    li      r10, VBL_FIELDS
vc_loop:
    CALL    wait_vbl
    bt      vc_fail
    add     #1, r9
    cmp/eq  r10, r9
    bf      vc_loop
    li      r0, TCNT0
    mov.l   @r0, r1
    bra     vc_store
    sub     r1, r8
vc_fail:
    mov     #0, r8
vc_store:
    li      r0, INFO
    mov.l   r8, @(4,r0)
    mov.l   r9, @(8,r0)
    LEAVE
    .pool

! ----------------------------------------------------------------------------
! measure(r4 = kernel, r5 = N) -> r0 = TMU0 ticks.  Kernels may clobber
! r0-r14 and FPU registers; they must balance the stack.
! ----------------------------------------------------------------------------
    .align 32
measure:
    ENTER
    mov     r4, r9
    mov     r5, r4
    li      r8, TCNT0
    mov.l   @r8, r0
    mov.l   r0, @-r15
    jsr     @r9
    nop
    li      r1, TCNT0
    mov.l   @r1, r1
    mov.l   @r15+, r0
    sub     r1, r0
    LEAVE
    .pool

! ----------------------------------------------------------------------------
! run_pass(r4 = pass 0/1)
! ----------------------------------------------------------------------------
run_pass:
    ENTER
    mov     r4, r8              ! pass
    mov     r8, r0
    shll2   r0
    li      r1, pass_ccr
    mov.l   @(r0,r1), r9        ! CCR for this pass
    mov     r9, r4
    CALL    ccr_set + P2OFS
    li      r1, CCR             ! INFO+36/+40: CCR read back (pass A / B)
    mov.l   @r1, r2
    li      r1, INFO + 36
    mov     r8, r0
    shll2   r0
    mov.l   r2, @(r0,r1)
    mov     r8, r4
    add     #6, r4
    CALL    diag_stage          ! stage 6 (pass A) / 7 (pass B)
    CRASHPOINT 6
    mov     #FIRST_TEST, r10    ! test index
rp_test:
    mov     r10, r0
    mov     r0, r1
    add     r0, r0
    add     r1, r0
    shll2   r0
    shll    r0                  ! *24
    li      r11, tests
    add     r0, r11             ! r11 = descriptor
    mov.l   @(4,r11), r12       ! N
    tst     r8, r8
    bt      rp_n
    shlr2   r12                 ! pass B: N / 4
rp_n:
    tst     r12, r12
    bf      rp_n_ok
    mov     #1, r12
rp_n_ok:
    mov     r8, r4
    mov     r10, r5
    CALL    diag_where          ! exception screen: WHERE A = pass, WHERE B = test
    mov     r8, r4
    mov     r10, r5
    CALL    draw_progress
    mov     r9, r4              ! invalidate IC + OC before each test
    CALL    ccr_set + P2OFS
    add     #-NRUNS*4, r15
    li      r0, SAFE            ! safe build: risky tests (flags bit 0) not run
    tst     r0, r0
    bt      rp_run0
    mov.l   @(12,r11), r0
    tst     #1, r0
    bt      rp_run0
    mov     #0, r0
    mov     #NRUNS, r1
    mov     r15, r2
rp_zero:
    mov.l   r0, @r2
    dt      r1
    bf/s    rp_zero
    add     #4, r2
    bra     rp_sorted
    nop
rp_run0:
    mov     #0, r13
rp_run:
    mov.l   @r11, r4
    mov     r12, r5
    CALL    measure
    mov     r13, r1
    shll2   r1
    add     r15, r1
    mov.l   r0, @r1
    add     #1, r13
    mov     r13, r0
    cmp/eq  #NRUNS, r0
    bf      rp_run
    mov     r15, r4
    mov     #NRUNS, r5
    CALL    sort_u32
rp_sorted:
    li      r0, NTESTS
    mul.l   r8, r0
    sts     macl, r0
    add     r10, r0
    shll2   r0
    shll2   r0
    li      r14, RESULTS
    add     r0, r14
    mov.l   @r15, r0
    mov.l   r0, @r14
    mov.l   @((NRUNS // 2) * 4,r15), r0
    mov.l   r0, @(4,r14)
    mov.l   @r15, r4
    mov     r12, r5
    CALL    cyc100
    mov.l   r0, @(8,r14)
    mov.l   @((NRUNS // 2) * 4,r15), r4
    mov     r12, r5
    CALL    cyc100
    mov.l   r0, @(12,r14)
    add     #NRUNS*4, r15
    add     #1, r10
    mov     r10, r0
    cmp/eq  #NTESTS, r0
    bt      rp_done
    bra     rp_test
    nop
rp_done:
    LEAVE
    .pool

    .align 4
pass_ccr:
    .long CCR_A, CCR_B

! ----------------------------------------------------------------------------
! sort_u32(r4 = array, r5 = n): insertion sort, unsigned ascending
! ----------------------------------------------------------------------------
sort_u32:
    mov     #1, r6
so_outer:
    cmp/hs  r5, r6
    bt      so_done
    mov     r6, r0
    shll2   r0
    mov.l   @(r0,r4), r1        ! key
    mov     r6, r2              ! j
so_inner:
    tst     r2, r2
    bt      so_place
    mov     r2, r0
    add     #-1, r0
    shll2   r0
    mov.l   @(r0,r4), r3        ! a[j-1]
    cmp/hi  r1, r3
    bf      so_place
    add     #4, r0
    mov.l   r3, @(r0,r4)
    bra     so_inner
    add     #-1, r2
so_place:
    mov     r2, r0
    shll2   r0
    mov.l   r1, @(r0,r4)
    bra     so_outer
    add     #1, r6
so_done:
    rts
    nop


! cyc100(r4 = ticks, r5 = N) -> r0 = ticks * 1600 / N (= CPU cycles per
! iteration x 100), 0xFFFFFFFF on overflow
cyc100:
    sts.l   pr, @-r15
    li      r1, 1600
    dmulu.l r1, r4
    mov     r5, r6
    sts     mach, r4
    sts     macl, r5
    cmp/hs  r6, r4
    bt      cy_ovf
    CALL    udiv64
    lds.l   @r15+, pr
    rts
    nop
cy_ovf:
    mov     #-1, r0
    lds.l   @r15+, pr
    rts
    nop
    .pool

! ----------------------------------------------------------------------------
! Screens
! ----------------------------------------------------------------------------
! build_title(r4 = page index, or -1 for none) -> linebuf
build_title:
    ENTER
    mov     r4, r8
    li      r4, tmpl_title
    li      r5, linebuf
    mov     #41, r6
    CALL    copy_n
    cmp/pz  r8
    bf      bt_out
    li      r1, linebuf + 32
    li      r4, str_page
    mov     r1, r5
    mov     #8, r6
    CALL    copy_n
    li      r1, linebuf + 37
    mov     r8, r0
    add     #49, r0
    mov.b   r0, @r1
    li      r1, linebuf + 39
    mov     #NPAGES + 48, r0
    mov.b   r0, @r1
bt_out:
    LEAVE
    .pool

boot_screen:
    sts.l   pr, @-r15
    CALL    clear_fb
    mov     #-1, r4
    CALL    build_title
    mov     #0, r4
    li      r5, C_YELLOW
    CALL    draw_line
    li      r4, str_boot
    mov     #0, r5
    mov     #2, r6
    li      r7, C_WHITE
    CALL    draw_str
    li      r4, str_ver
    li      r0, SAFE
    tst     r0, r0
    bt      bs_ver
    li      r4, str_ver_safe
bs_ver:
    mov     #0, r5
    mov     #7, r6
    li      r7, C_GREY
    CALL    draw_str
    lds.l   @r15+, pr
    rts
    nop
    .pool

! draw_progress(r4 = pass, r5 = test)
draw_progress:
    ENTER
    mov     r4, r8
    mov     r5, r9
    li      r4, tmpl_prog
    li      r5, linebuf
    mov     #30, r6
    CALL    copy_n
    li      r1, linebuf + 13
    mov     r8, r0
    add     #65, r0
    mov.b   r0, @r1
    mov     r9, r4
    mov     #2, r5
    mov     #0, r6
    li      r7, linebuf + 21
    CALL    fmt_udec
    li      r4, NTESTS
    mov     #2, r5
    mov     #0, r6
    li      r7, linebuf + 27
    CALL    fmt_udec
    mov     #4, r4
    li      r5, C_WHITE
    CALL    draw_line
    LEAVE
    .pool

! put_cksum: linebuf[38..39] = hex cksum(linebuf[0..37])
put_cksum:
    sts.l   pr, @-r15
    li      r4, linebuf
    mov     #38, r5
    CALL    cksum
    mov     r0, r4
    mov     #2, r5
    li      r6, linebuf + 38
    CALL    fmt_hex
    lds.l   @r15+, pr
    rts
    nop
    .pool

! build_l1(r4 = pass): "PASS A  CCR=0909  CABLE=0  MODE=VGA     CK"
build_l1:
    ENTER
    mov     r4, r8
    li      r4, tmpl_l1
    li      r5, linebuf
    mov     #41, r6
    CALL    copy_n
    li      r1, linebuf + 5
    mov     r8, r0
    add     #65, r0
    mov.b   r0, @r1
    mov     r8, r0
    shll2   r0
    li      r1, INFO + 36       ! CCR as read back during the pass
    mov.l   @(r0,r1), r4
    mov     #4, r5
    li      r6, linebuf + 12
    CALL    fmt_hex
    li      r1, INFO
    mov.l   @(12,r1), r0
    add     #48, r0
    li      r1, linebuf + 24
    mov.b   r0, @r1
    li      r1, INFO
    mov.l   @(16,r1), r0
    shll2   r0
    li      r4, mode_names
    add     r0, r4
    li      r5, linebuf + 32
    mov     #4, r6
    CALL    copy_n
    CALL    put_cksum
    LEAVE
    .pool

! build_l2: "VBL 120F  ticks TK  59.940HZ  CK"
build_l2:
    ENTER
    li      r4, tmpl_l2
    li      r5, linebuf
    mov     #41, r6
    CALL    copy_n
    li      r1, INFO
    mov.l   @(8,r1), r8         ! fields
    mov.l   @(4,r1), r9         ! ticks
    mov     r8, r4
    mov     #3, r5
    mov     #0, r6
    li      r7, linebuf + 4
    CALL    fmt_udec
    tst     r9, r9
    bt      l2_novbl
    mov     r9, r4
    mov     #9, r5
    mov     #0, r6
    li      r7, linebuf + 10
    CALL    fmt_udec
    ! Hz x 1000 = fields * 12.5e6 * 1000 / ticks
    li      r1, 12500000
    mul.l   r8, r1
    sts     macl, r1
    li      r2, 1000
    dmulu.l r1, r2
    sts     mach, r4
    sts     macl, r5
    mov     r9, r6
    CALL    udiv64
    mov     r0, r4
    mov     #7, r5
    mov     #3, r6
    li      r7, linebuf + 23
    CALL    fmt_udec
    bra     l2_ck
    nop
l2_novbl:
    li      r4, str_novbl
    li      r5, linebuf + 10
    mov     #9, r6
    CALL    copy_n
l2_ck:
    CALL    put_cksum
    LEAVE
    .pool

! build_test_row(r4 = pass, r5 = test)
build_test_row:
    ENTER
    mov     r4, r8
    mov     r5, r9
    CALL    clear_line
    mov     r9, r0
    mov     r0, r1
    add     r0, r0
    add     r1, r0
    shll2   r0
    shll    r0
    li      r10, tests
    add     r0, r10             ! descriptor
    li      r0, NTESTS
    mul.l   r8, r0
    sts     macl, r0
    add     r9, r0
    shll2   r0
    shll2   r0
    li      r11, RESULTS
    add     r0, r11             ! results
    mov     r9, r4
    mov     #2, r5
    mov     #0, r6
    li      r7, linebuf
    CALL    fmt_udec
    mov     r10, r4
    add     #16, r4
    li      r5, linebuf + 3
    mov     #7, r6
    CALL    copy_n
    mov.l   @(8,r11), r4
    mov     #7, r5
    mov     #2, r6
    li      r7, linebuf + 11
    CALL    fmt_udec
    mov.l   @(12,r11), r4
    mov     #7, r5
    mov     #2, r6
    li      r7, linebuf + 19
    CALL    fmt_udec
    mov.l   @(8,r10), r4
    mov     #4, r5
    mov     #1, r6
    li      r7, linebuf + 27
    CALL    fmt_udec
    mov.l   @(8,r10), r12       ! insn x 10
    tst     r12, r12
    bt      tr_nocpi
    mov.l   @(8,r11), r1        ! cyc x 100
    mov     #10, r2
    dmulu.l r1, r2
    sts     mach, r4
    sts     macl, r5
    mov     r12, r6
    cmp/hs  r6, r4
    bt      tr_nocpi
    CALL    udiv64
    mov     r0, r4
    mov     #5, r5
    mov     #2, r6
    li      r7, linebuf + 32
    CALL    fmt_udec
    bra     tr_ck
    nop
tr_nocpi:
    li      r1, linebuf + 36
    mov     #45, r0
    mov.b   r0, @r1
tr_ck:
    CALL    put_cksum
    LEAVE
    .pool

! draw_page(r4 = page)
draw_page:
    ENTER
    mov     r4, r8
    mov     r8, r9
    shlr    r9                  ! pass
    mov     r8, r0
    and     #1, r0
    mov     #ROWS_PER_PAGE, r1
    mul.l   r1, r0
    sts     macl, r10           ! first test
    CALL    clear_fb
    mov     r8, r4
    CALL    build_title
    mov     #0, r4
    li      r5, C_YELLOW
    CALL    draw_line
    mov     r9, r4
    CALL    build_l1
    mov     #1, r4
    li      r5, C_CYAN
    CALL    draw_line
    CALL    build_l2
    mov     #2, r4
    li      r5, C_CYAN
    CALL    draw_line
    li      r4, str_hdr
    mov     #0, r5
    mov     #3, r6
    li      r7, C_GREEN
    CALL    draw_str
    mov     #4, r11             ! screen row
    mov     #ROWS_PER_PAGE, r12
dp_loop:
    mov     r10, r0
    cmp/eq  #NTESTS, r0
    bt      dp_foot
    mov     r9, r4
    mov     r10, r5
    CALL    build_test_row
    mov     r11, r4
    li      r5, C_WHITE
    CALL    draw_line
    add     #1, r10
    add     #1, r11
    dt      r12
    bf      dp_loop
dp_foot:
    li      r4, str_foot
    mov     #0, r5
    mov     #24, r6
    li      r7, C_GREY
    CALL    draw_str
    li      r1, INFO
    mov.l   @(28,r1), r0
    add     #1, r0
    mov.l   r0, @(28,r1)
    LEAVE
    .pool

display_loop:
    mov     #0, r8
dl_page:
    mov     r8, r4
    CALL    draw_page
    li      r9, PAGE_FIELDS
dl_wait:
    CALL    wait_vbl
    bt      dl_next
    dt      r9
    bf      dl_wait
dl_next:
    add     #1, r8
    mov     r8, r0
    cmp/eq  #NPAGES, r0
    bf      dl_page
    bra     dl_page
    mov     #0, r8
    .pool

! ----------------------------------------------------------------------------
! Data
! ----------------------------------------------------------------------------
tmpl_title: .ascii "ILLBLEED RECOMP TIMING PROBE            "
            .byte 0
str_page:   .ascii "PAGE 1/4"
tmpl_l1:    .ascii "PASS A  CCR=0000  CABLE=0  MODE=XXXX    "
            .byte 0
tmpl_l2:    .ascii "VBL    F            TK        HZ        "
            .byte 0
str_hdr:    .asciz "ID NAME    MIN-CYC MED-CYC INSN   CPI CK"
str_foot:   .asciz "200MHZ CYCLES/ITER, MIN+MEDIAN OF 7 RUNS"
tmpl_prog:  .asciz "RUNNING PASS A  TEST 00 OF 00"
str_boot:   .asciz "MEASURING VBLANK RATE (2 S)..."
str_novbl:  .ascii "NO VBLANK"
mode_names: .ascii "VGA NTSCPAL "
str_ver:    .asciz "VERSION 1.002"
str_ver_safe: .asciz "VERSION 1.002 SAFE (CACHES OFF, NO SQ)"

! ============================================================================
! Kernels.  Entry: r4 = N (iterations).  The counted loop body runs from
! k_X_L to k_X_E (inclusive of the closing branch and any delay slot).
! Loop heads are 32-byte aligned (one I-cache line); padding is nops,
! executed once before the loop.
! ============================================================================
    .align 32
k_null:
    rts
    nop

    .align 32
k_empty:
k_empty_L:
    dt      r4
    bf      k_empty_L
k_empty_E:
    rts
    nop

    .align 32
k_emptys:
k_emptys_L:
    dt      r4
    bf/s    k_emptys_L
    nop
k_emptys_E:
    rts
    nop

k_adddep:
    mov     #1, r1
    mov     #0, r2
    .align 32
k_adddep_L:
    .rept 16
    add     r1, r2
    .endr
    dt      r4
    bf      k_adddep_L
k_adddep_E:
    rts
    nop

k_addind:
    mov     #1, r1
    .align 32
k_addind_L:
    .rept 2
    add     r1, r2
    add     r1, r3
    add     r1, r5
    add     r1, r6
    add     r1, r7
    add     r1, r8
    add     r1, r9
    add     r1, r10
    .endr
    dt      r4
    bf      k_addind_L
k_addind_E:
    rts
    nop

k_addmov:
    mov     #1, r1
    .align 32
k_addmov_L:
    .rept 8
    add     r1, r2
    mov     r3, r5
    .endr
    dt      r4
    bf      k_addmov_L
k_addmov_E:
    rts
    nop

k_addld:
    li      r8, BUF_HIT
    mov     #1, r1
    .align 32
k_addld_L:
    .rept 8
    add     r1, r2
    mov.l   @r8, r3
    .endr
    dt      r4
    bf      k_addld_L
k_addld_E:
    rts
    nop
    .pool

! sequential loads, 4 KB buffer (cache-resident after the first sweep);
! outer loop every 128 iterations (not counted: 4 insns / 128 iterations)
k_ldhit:
    li      r8, BUF_HIT
    li      r9, 128
    shlr2   r4
    shlr2   r4
    shlr2   r4
    shlr    r4
    .align 32
k_ldhit_O:
    mov     r8, r1
    mov     r9, r5
k_ldhit_L:
    .rept 8
    mov.l   @r1+, r2
    .endr
    dt      r5
    bf      k_ldhit_L
k_ldhit_E:
    dt      r4
    bf      k_ldhit_O
    rts
    nop
    .pool

! sequential loads streaming through 2 MB (one miss per 32-byte line)
k_ldseq:
    li      r1, BUF_BIG
    .align 32
k_ldseq_L:
    .rept 8
    mov.l   @r1+, r2
    .endr
    dt      r4
    bf      k_ldseq_L
k_ldseq_E:
    rts
    nop
    .pool

! stride-32 loads (every load a new line: miss latency)
k_ldstr:
    li      r1, BUF_BIG
    mov     #32, r3
    .align 32
k_ldstr_L:
    .rept 8
    mov.l   @r1, r2
    add     r3, r1
    .endr
    dt      r4
    bf      k_ldstr_L
k_ldstr_E:
    rts
    nop
    .pool

! store, add, dt, bf (fill-loop shape) to P1 (write-through with CCR 0x0909)
k_stp1:
    li      r1, BUF_BIG
    mov     #0, r0
    .align 32
k_stp1_L:
    mov.l   r0, @r1
    add     #4, r1
    dt      r4
    bf      k_stp1_L
k_stp1_E:
    rts
    nop
    .pool

.macro ST8
    mov.l   r0, @r1
    mov.l   r0, @(4,r1)
    mov.l   r0, @(8,r1)
    mov.l   r0, @(12,r1)
    mov.l   r0, @(16,r1)
    mov.l   r0, @(20,r1)
    mov.l   r0, @(24,r1)
    mov.l   r0, @(28,r1)
    add     #32, r1
.endm

k_stp1x8:
    li      r1, BUF_BIG
    mov     #0, r0
    .align 32
k_stp1x8_L:
    ST8
    dt      r4
    bf      k_stp1x8_L
k_stp1x8_E:
    rts
    nop
    .pool

! same shapes to P0 (copy-back with CCR 0x0909)
k_stp0:
    li      r1, BUF_BIG & 0x1FFFFFFF
    mov     #0, r0
    .align 32
k_stp0_L:
    mov.l   r0, @r1
    add     #4, r1
    dt      r4
    bf      k_stp0_L
k_stp0_E:
    rts
    nop
    .pool

k_stp0x8:
    li      r1, BUF_BIG & 0x1FFFFFFF
    mov     #0, r0
    .align 32
k_stp0x8_L:
    ST8
    dt      r4
    bf      k_stp0x8_L
k_stp0x8_E:
    rts
    nop
    .pool

! copy-back store hits: 4 KB P0 buffer, outer loop every 128 iterations
k_stcbhit:
    li      r8, BUF_HITP0
    li      r9, 128
    mov     #0, r0
    shlr2   r4
    shlr2   r4
    shlr2   r4
    shlr    r4
    .align 32
k_stcbhit_O:
    mov     r8, r1
    mov     r9, r5
k_stcbhit_L:
    ST8
    dt      r5
    bf      k_stcbhit_L
k_stcbhit_E:
    dt      r4
    bf      k_stcbhit_O
    rts
    nop
    .pool

! uncached (P2) main RAM
k_ldp2:
    li      r1, BUF_BIG | 0xA0000000
    .align 32
k_ldp2_L:
    mov.l   @r1+, r2
    dt      r4
    bf      k_ldp2_L
k_ldp2_E:
    rts
    nop
    .pool

k_stp2:
    li      r1, BUF_BIG | 0xA0000000
    mov     #0, r0
    .align 32
k_stp2_L:
    mov.l   r0, @r1
    add     #4, r1
    dt      r4
    bf      k_stp2_L
k_stp2_E:
    rts
    nop
    .pool

! VRAM (P2): 64-bit area 0xA4400000, 32-bit area 0xA5400000 (both away from
! the displayed framebuffer)
k_vr64:
    li      r1, 0xA4400000
    mov     #0, r0
    .align 32
k_vr64_L:
    mov.l   r0, @r1
    add     #4, r1
    dt      r4
    bf      k_vr64_L
k_vr64_E:
    rts
    nop
    .pool

k_vr32:
    li      r1, 0xA5400000
    mov     #0, r0
    .align 32
k_vr32_L:
    mov.l   r0, @r1
    add     #4, r1
    dt      r4
    bf      k_vr32_L
k_vr32_E:
    rts
    nop
    .pool

k_vr32x8:
    li      r1, 0xA5400000
    mov     #0, r0
    .align 32
k_vr32x8_L:
    ST8
    dt      r4
    bf      k_vr32x8_L
k_vr32x8_E:
    rts
    nop
    .pool

k_vr32ld:
    li      r1, 0xA5400000
    .align 32
k_vr32ld_L:
    mov.l   @r1+, r2
    dt      r4
    bf      k_vr32ld_L
k_vr32ld_E:
    rts
    nop
    .pool

! store queues: 8 stores + pref per 32 bytes.  QACR0/1 = area bits 28:26
.macro SQ8
    mov.l   r0, @r1
    mov.l   r0, @(4,r1)
    mov.l   r0, @(8,r1)
    mov.l   r0, @(12,r1)
    mov.l   r0, @(16,r1)
    mov.l   r0, @(20,r1)
    mov.l   r0, @(24,r1)
    mov.l   r0, @(28,r1)
    pref    @r1
    add     #32, r1
.endm

k_sqvram:
    li      r1, QACR0
    mov     #((0x05400000 >> 26) & 7) << 2, r0
    mov.l   r0, @r1
    mov.l   r0, @(4,r1)
    li      r1, 0xE0000000 | (0x05400000 & 0x03FFFFE0)
    mov     #0, r0
    .align 32
k_sqvram_L:
    SQ8
    dt      r4
    bf      k_sqvram_L
k_sqvram_E:
    rts
    nop
    .pool

k_sqram:
    li      r1, QACR0
    mov     #((0x0C200000 >> 26) & 7) << 2, r0
    mov.l   r0, @r1
    mov.l   r0, @(4,r1)
    li      r1, 0xE0000000 | (0x0C200000 & 0x03FFFFE0)
    mov     #0, r0
    .align 32
k_sqram_L:
    SQ8
    dt      r4
    bf      k_sqram_L
k_sqram_E:
    rts
    nop
    .pool

! memcpy-like: mov.l @rS+,r0 / mov.l r0,@-rD pairs, 32 bytes per iteration
.macro CPY8
    .rept 8
    mov.l   @r1+, r0
    mov.l   r0, @-r2
    .endr
.endm

k_mcpyhit:
    li      r8, BUF_HIT
    li      r9, BUF_HIT2E
    li      r10, 128
    shlr2   r4
    shlr2   r4
    shlr2   r4
    shlr    r4
    .align 32
k_mcpyhit_O:
    mov     r8, r1
    mov     r9, r2
    mov     r10, r5
k_mcpyhit_L:
    CPY8
    dt      r5
    bf      k_mcpyhit_L
k_mcpyhit_E:
    dt      r4
    bf      k_mcpyhit_O
    rts
    nop
    .pool

k_mcpybig:
    li      r1, BUF_BIG
    li      r2, BUF_BIG2
    mov     r4, r0
    shll2   r0
    shll2   r0
    shll    r0
    add     r0, r2              ! destination end = BUF_BIG2 + N * 32
    .align 32
k_mcpybig_L:
    CPY8
    dt      r4
    bf      k_mcpybig_L
k_mcpybig_E:
    rts
    nop
    .pool

! calls
    .align 32
f_empty:
    rts
    nop

    .align 32
f_small:                        ! 7 instructions
    mov.l   r14, @-r15
    mov     r5, r14
    add     r6, r14
    add     r14, r7
    mov.l   @r15+, r14
    rts
    add     #1, r7

    .align 32
f_mid:                          ! 6 instructions + f_empty (2)
    sts.l   pr, @-r15
    jsr     @r9
    nop
    lds.l   @r15+, pr
    rts
    nop

k_call0:
    sts.l   pr, @-r15           ! the kernel's own return address (jsr below overwrites PR)
    li      r8, f_empty
    .align 32
k_call0_L:
    jsr     @r8
    nop
    dt      r4
    bf      k_call0_L
k_call0_E:
    lds.l   @r15+, pr
    rts
    nop
    .pool

k_callsm:
    sts.l   pr, @-r15
    li      r8, f_small
    mov     #1, r6
    mov     #0, r7
    .align 32
k_callsm_L:
    jsr     @r8
    mov     r4, r5
    dt      r4
    bf      k_callsm_L
k_callsm_E:
    lds.l   @r15+, pr
    rts
    nop
    .pool

k_callnst:
    sts.l   pr, @-r15
    li      r8, f_mid
    li      r9, f_empty
    .align 32
k_callnst_L:
    jsr     @r8
    nop
    dt      r4
    bf      k_callnst_L
k_callnst_E:
    lds.l   @r15+, pr
    rts
    nop
    .pool

! FPU (single precision, FPSCR = 0x00040000)
k_fadddep:
    fldi1   fr1
    fldi0   fr0
    .align 32
k_fadddep_L:
    .rept 8
    fadd    fr1, fr0
    .endr
    dt      r4
    bf      k_fadddep_L
k_fadddep_E:
    rts
    nop

k_faddind:
    fldi1   fr1
    fldi0   fr2
    fldi0   fr3
    fldi0   fr4
    fldi0   fr5
    fldi0   fr6
    fldi0   fr7
    fldi0   fr8
    fldi0   fr9
    .align 32
k_faddind_L:
    fadd    fr1, fr2
    fadd    fr1, fr3
    fadd    fr1, fr4
    fadd    fr1, fr5
    fadd    fr1, fr6
    fadd    fr1, fr7
    fadd    fr1, fr8
    fadd    fr1, fr9
    dt      r4
    bf      k_faddind_L
k_faddind_E:
    rts
    nop

k_fmuldep:
    fldi1   fr1
    fldi1   fr0
    .align 32
k_fmuldep_L:
    .rept 8
    fmul    fr1, fr0
    .endr
    dt      r4
    bf      k_fmuldep_L
k_fmuldep_E:
    rts
    nop

k_fmacdep:
    fldi1   fr0
    fldi1   fr1
    fldi0   fr2
    .align 32
k_fmacdep_L:
    .rept 8
    fmac    fr0, fr1, fr2
    .endr
    dt      r4
    bf      k_fmacdep_L
k_fmacdep_E:
    rts
    nop

k_fmovld:
    li      r1, BUF_HIT
    .align 32
k_fmovld_L:
    fmov.s  @r1, fr2
    fmov.s  @r1, fr3
    fmov.s  @r1, fr4
    fmov.s  @r1, fr5
    fmov.s  @r1, fr6
    fmov.s  @r1, fr7
    fmov.s  @r1, fr8
    fmov.s  @r1, fr9
    dt      r4
    bf      k_fmovld_L
k_fmovld_E:
    rts
    nop
    .pool

k_ftrv:
    frchg                       ! XMTRX = identity
    fldi1   fr0
    fldi0   fr1
    fldi0   fr2
    fldi0   fr3
    fldi0   fr4
    fldi1   fr5
    fldi0   fr6
    fldi0   fr7
    fldi0   fr8
    fldi0   fr9
    fldi1   fr10
    fldi0   fr11
    fldi0   fr12
    fldi0   fr13
    fldi0   fr14
    fldi1   fr15
    frchg
    fldi1   fr0
    fldi1   fr1
    fldi1   fr2
    fldi1   fr3
    fldi1   fr4
    fldi1   fr5
    fldi1   fr6
    fldi1   fr7
    fldi1   fr8
    fldi1   fr9
    fldi1   fr10
    fldi1   fr11
    fldi1   fr12
    fldi1   fr13
    fldi1   fr14
    fldi1   fr15
    .align 32
k_ftrv_L:
    .rept 2
    ftrv    xmtrx, fv0
    ftrv    xmtrx, fv4
    ftrv    xmtrx, fv8
    ftrv    xmtrx, fv12
    .endr
    dt      r4
    bf      k_ftrv_L
k_ftrv_E:
    rts
    nop

k_fdiv:
    fldi1   fr1
    fldi1   fr0
    .align 32
k_fdiv_L:
    .rept 4
    fdiv    fr1, fr0
    .endr
    dt      r4
    bf      k_fdiv_L
k_fdiv_E:
    rts
    nop

! branches: four taken bra per iteration
k_brtake:
    .align 32
k_brtake_L:
    bra     k_brtake_1
    nop
k_brtake_1:
    bra     k_brtake_2
    nop
k_brtake_2:
    bra     k_brtake_3
    nop
k_brtake_3:
    bra     k_brtake_4
    nop
k_brtake_4:
    dt      r4
    bf      k_brtake_L
k_brtake_E:
    rts
    nop

! conditional branch taken on every other iteration (N even): 5.5 insns/iter
k_bralt:
    mov     #0, r2
    .align 32
k_bralt_L:
    mov     r4, r0
    tst     #1, r0
    bt      k_bralt_S
    add     #1, r2
k_bralt_S:
    dt      r4
    bf      k_bralt_L
k_bralt_E:
    rts
    nop

! register read cost: TMU0 TCNT0 (P4, Pphi domain) and Holly SPG_STATUS
k_tmurd:
    li      r8, TCNT0
    .align 32
k_tmurd_L:
    .rept 8
    mov.l   @r8, r0
    .endr
    dt      r4
    bf      k_tmurd_L
k_tmurd_E:
    rts
    nop
    .pool

k_hollyrd:
    li      r8, 0xA05F810C
    .align 32
k_hollyrd_L:
    .rept 8
    mov.l   @r8, r0
    .endr
    dt      r4
    bf      k_hollyrd_L
k_hollyrd_E:
    rts
    nop
    .pool

! ============================================================================
! Test table: kernel, N (pass A), instructions per iteration x 10, flags,
! 8-character name (7 shown).
! ============================================================================
.macro TEST nm, fn, iters, ins
    .long   \fn, \iters, \ins, 0
    .ascii  \nm
.endm
.macro TESTL nm, fn, iters
    .long   \fn, \iters, (\fn_E - \fn_L) * 5, 0
    .ascii  \nm
.endm
.macro TESTLR nm, fn, iters
    .long   \fn, \iters, (\fn_E - \fn_L) * 5, 1      ! flags bit 0: skipped by SAFE builds
    .ascii  \nm
.endm

    .align 4
tests:
    TEST    "MEASOVH ", k_null,     1,       0
    TESTL   "EMPTY   ", k_empty,    1048576
    TESTL   "EMPTYDS ", k_emptys,   1048576
    TESTL   "ADDDEP  ", k_adddep,   131072
    TESTL   "ADDIND  ", k_addind,   131072
    TESTL   "ADD+MOV ", k_addmov,   131072
    TESTL   "ADD+LD  ", k_addld,    131072
    TESTL   "LDHIT   ", k_ldhit,    262144
    TESTL   "LDSEQ2M ", k_ldseq,    65536
    TESTL   "LDSTR32 ", k_ldstr,    16384
    TESTL   "STP1WT  ", k_stp1,     65536
    TESTL   "STP1WT8 ", k_stp1x8,   8192
    TESTL   "STP0CB  ", k_stp0,     65536
    TESTL   "STP0CB8 ", k_stp0x8,   8192
    TESTL   "STCBHIT ", k_stcbhit,  65536
    TESTL   "LDP2    ", k_ldp2,     16384
    TESTL   "STP2    ", k_stp2,     16384
    TESTL   "VRAM64  ", k_vr64,     65536
    TESTL   "VRAM32  ", k_vr32,     65536
    TESTL   "VR32X8  ", k_vr32x8,   8192
    TESTL   "VR32LD  ", k_vr32ld,   8192
    TESTLR  "SQVRAM  ", k_sqvram,   8192
    TESTLR  "SQRAM   ", k_sqram,    8192
    TESTL   "MCPYHIT ", k_mcpyhit,  65536
    TESTL   "MCPYBIG ", k_mcpybig,  8192
    TEST    "CALL0   ", k_call0,    262144,  (k_call0_E - k_call0_L) * 5 + 20
    TEST    "CALLSM  ", k_callsm,   262144,  (k_callsm_E - k_callsm_L) * 5 + 70
    TEST    "CALLNST ", k_callnst,  131072,  (k_callnst_E - k_callnst_L) * 5 + 80
    TESTL   "FADDDEP ", k_fadddep,  131072
    TESTL   "FADDIND ", k_faddind,  131072
    TESTL   "FMULDEP ", k_fmuldep,  131072
    TESTL   "FMACDEP ", k_fmacdep,  131072
    TESTL   "FMOVLD  ", k_fmovld,   131072
    TESTL   "FTRV    ", k_ftrv,     131072
    TESTL   "FDIV    ", k_fdiv,     65536
    TESTL   "BRTAKEN ", k_brtake,   131072
    TEST    "BRALT   ", k_bralt,    262144,  55
    TESTL   "TMUREAD ", k_tmurd,    16384
    TESTL   "HOLLYRD ", k_hollyrd,  16384
tests_end:

    .assert (k_bralt_E - k_bralt_L) == 12, "bralt shape"
    .assert str_page - tmpl_title == 41, "title template length"
    .assert tmpl_l2 - tmpl_l1 == 41, "l1 template length"
    .assert str_hdr - tmpl_l2 == 41, "l2 template length"
    .assert str_foot - str_hdr == 41, "header length"
    .assert tmpl_prog - str_foot == 41, "footer length"
    .assert str_boot - tmpl_prog == 30, "progress template length"
    .assert NPAGES <= 9, "page digit"
    .assert NTESTS <= 99, "test count"
    .assert tests_end <= RESULTS, "program overlaps RESULTS"
end_of_program:
