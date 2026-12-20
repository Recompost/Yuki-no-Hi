! ============================================================================
! Dreamcast hardware probe disc 3 (1ST_READ.BIN, entered at 0x8C010000)
!
! Original work, MIT licence (part of illbleed-recomp).  Build with
! build3.py, which runs harness/probe3_expect.c (expected values from the
! bit-exact FPU model in third_party/sh4_fpu_approx and from our runtime's
! IEEE semantics) and writes gen/probe3_data.s.
!
! Questions:
!   1. FPU  Does the hardware match the bit-exact model (FSCA every angle,
!           FSRRA every input in [1, 4) and every exponent, FIPR / FTRV random
!           vectors, FPSCR flag cases), RN and RZ, DN = 1 and DN = 0?  Do
!           FADD .. FTRC match our runtime's host semantics (DN = 1)?
!   2. CLOCK CPU cycles (performance counter), TMU0 and vblanks against the
!           AICA RTC: is the CPU clock 199.49 MHz and TMU0 = CPU / 16?
!
! Each FPU test computes its outputs into BUF block by block; every block is
! hashed (FNV-1a over words) and compared with the expected block hash, and
! the first NFULL words are also compared word by word.  The summary page
! shows PASS / FAIL and the total hash; the detail pages show the first wrong
! word (input, hardware value, expected value).
!
! An FPU exception trap (EXPEVT 0x120) is counted and skipped, so a trap
! cannot stop the disc; any other exception shows the exception screen.
! Entry: as probe2.s (SR.BL = 1, dead VBR, caches off; see dclib/hw.s).
! ============================================================================

    .equ STACK_TOP,   0x8C0F0000
    .equ INFO,        0x8C0BFF00   ! +0 magic, +28 pages drawn, +32 version,
                                   ! +36 stage, +44 pages, +48 TEXT, +52 RES
    .equ TEXT,        0x8C0C0000
    .equ RES,         0x8C0D0000
    .equ RES_CLK,     RES
    .equ RES_T,       RES + 0x200  ! per test TRES bytes (see R_ offsets)
    .equ TRES,        512
    .equ BUF,         0x8C200000   ! one block of outputs (up to 256 KiB)
    .equ MAGIC_RUN,   0x204E5552
    .equ MAGIC_DONE,  0x454E4F44
    .equ VERSION,     0x0300

    .equ CLOCK_SECS,  20
    .equ HOLD_FIELDS, 420
    .equ PAGE_FIELDS, 480
    .equ CRASH_AT,    0
    .equ SAFE,        0

    .equ TEXT_X0,     80
    .equ TEXT_Y0,     32
    .equ ROWB,        44
    .equ NPAGES,      6
    .equ PG_SUM,      0
    .equ PG_DET1,     1
    .equ PG_DET2,     2
    .equ PG_SPEC,     3
    .equ PG_EDGE,     4
    .equ PG_CLOCK,    5

    .equ CCR_A,       0x0909
    .equ RTC_HI,      0xA0710000
    .equ RTC_LO,      0xA0710004
    .equ TICKS_S,     12500000
    .equ PMCR1,       0xFF000084
    .equ PMCTR1H,     0xFF100004
    .equ FNV0,        0x811C9DC5
    .equ FNVP,        0x01000193
    .equ FPSCR_STD,   0x00040000

    .equ C_RED,       0xF800
    .equ C_ORANGE,    0xFC00

    ! test descriptor (gen/probe3_data.s), DSZ bytes
    .equ DSZ,     80
    .equ D_KERN,  0
    .equ D_N,     4
    .equ D_B,     8
    .equ D_NFULL, 12
    .equ D_MASK,  16
    .equ D_EXP,   20
    .equ D_RZ,    24
    .equ D_BLK,   28
    .equ D_TOTAL, 32
    .equ D_P1,    36               ! FPSCR
    .equ D_P2,    40               ! seed / case table
    .equ D_P3,    44               ! exponent bases / case count
    .equ D_P4,    48               ! cases: 1 = FPSCR recorded
    .equ D_KIND,  52               ! input shown for a wrong word (input_of)
    .equ D_WPV,   56               ! words per vector, log2
    .equ D_NAME,  64               ! 12 characters
    ! per-test results (RES_T + test x TRES)
    .equ R_TOTAL, 0
    .equ R_WBAD,  4
    .equ R_WFIRST, 8
    .equ R_WHW,   12
    .equ R_WEX,   16
    .equ R_BBAD,  20
    .equ R_BFIRST, 24
    .equ R_BHW,   28
    .equ R_BEX,   32
    .equ R_TRAPS, 36
    .equ R_PASS,  40
    .equ R_MOD8,  48               ! 8 counts of wrong words by k & 7
    .equ R_LN,    80               ! list length, list at R_LIST: (k, hw, ex) x 24
    .equ R_LIST,  96
    .equ LISTMAX, 24

    .include "dclib/hw.s"
    .include "dclib/macros.s"

    .org 0x8C010000
start:
    DIAG_ENTRY
    li      r15, STACK_TOP
    CALL    diag_install        ! stage 1: diag VBR, SR.BL = 0
    li      r0, p3_vec - 0x100  ! own VBR: FPU traps are counted and skipped
    ldc     r0, vbr
    li      r0, 0x400000F0      ! MD = 1, RB = 0 (handlers use bank 1), BL = 0
    ldc     r0, sr
    CRASHPOINT 1
    li      r0, FPSCR_STD
    lds     r0, fpscr
    li      r1, ccr_disabled
    mov     #0, r0
    mov.l   r0, @r1
    li      r1, INFO
    li      r0, MAGIC_RUN
    mov.l   r0, @r1
    mov     #0, r0
    mov.l   r0, @(28,r1)
    li      r0, VERSION
    mov.l   r0, @(32,r1)
    mov     #NPAGES, r0
    mov.l   r0, @(44,r1)
    li      r0, TEXT
    mov.l   r0, @(48,r1)
    li      r0, RES
    mov.l   r0, @(52,r1)
    CALL    video_init
    CALL    diag_fb_ready
    mov     #2, r4
    CALL    diag_stage
    CRASHPOINT 2
    li      r4, CCR_A
    CALL    ccr_set + P2OFS
    mov     #3, r4
    CALL    diag_stage
    CRASHPOINT 3
    CALL    tmu_init
    CALL    pm_start
    mov     #4, r4
    CALL    diag_stage
    CRASHPOINT 4
    CALL    text_init

    ! ---- 1. FPU tests, the summary page filling in as they finish ----
    mov     #5, r4
    CALL    stage_bar
    mov     #PG_SUM, r4
    CALL    show_page
    mov     #0, r8
m_test:
    mov     #1, r4
    mov     r8, r5
    CALL    diag_where
    mov     r8, r4
    CALL    run_test
    mov     r8, r4
    CALL    sum_row
    mov     #PG_SUM, r4
    mov     r8, r5
    add     #2, r5
    CALL    draw_row
    add     #1, r8
    mov     r8, r0
    cmp/eq  #NTESTS, r0
    bf      m_test
    CALL    result_pages
    mov     #PG_SUM, r4
    CALL    reveal

    ! ---- 2. clock ----
    mov     #2, r4
    mov     #0, r5
    CALL    diag_where
    mov     #6, r4
    CALL    stage_bar
    CALL    clock_page_head
    mov     #PG_CLOCK, r4
    CALL    show_page
    CALL    clock_test
    CALL    clock_page

    li      r1, INFO
    li      r0, MAGIC_DONE
    mov.l   r0, @r1
all_done:                       ! (emulator runs put a breakpoint here)
    nop
    mov     #0, r8
dl_page:
    mov     r8, r4
    CALL    show_page
    mov     #8, r4
    CALL    stage_bar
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

    .include "dclib/sys.s"
    .include "dclib/video.s"
    .include "dclib/text.s"
    .include "dclib/diag.s"

! ============================================================================
! Vectors: FPU exception (EXPEVT 0x120) -> count it, skip the instruction;
! everything else -> the diag exception screen.  Entered with RB = 1.
! ============================================================================
    .align 4
p3_vec:
    li      r1, EXPEVT
    mov.l   @r1, r0
    li      r2, 0x120
    cmp/eq  r2, r0
    bf      p3_other
    li      r1, trap_count
    mov.l   @r1, r0
    add     #1, r0
    mov.l   r0, @r1
    stc     spc, r0
    add     #2, r0
    ldc     r0, spc
    rte
    nop
p3_other:
    li      r1, diag_exc
    jmp     @r1
    mov     #1, r0
    .pool
p3_vpad:
    .space  p3_vec + 0x300 - p3_vpad
p3_v400:
    li      r1, diag_exc
    jmp     @r1
    mov     #4, r0
    .pool
p3_v4pad:
    .space  p3_v400 + 0x200 - p3_v4pad
p3_v600:
    li      r1, diag_exc
    jmp     @r1
    mov     #6, r0
    .pool
    .assert p3_v400 - p3_vec == 0x300
    .assert p3_v600 - p3_vec == 0x500

! pm_start: performance counter 1 counting CPU cycles (elapsed time mode)
pm_start:
    li      r1, PMCR1
    mov     #0, r0
    mov.w   r0, @r1
    li      r0, 0x2000          ! clear
    mov.w   r0, @r1
    li      r0, 0xC023          ! enable + start, mode 0x23, CPU clock
    rts
    mov.w   r0, @r1
    .pool

! pm_read(r4 = destination): 48-bit counter -> (high, low).  r0-r3 only.
pm_read:
    li      r1, PMCTR1H
pm_again:
    mov.l   @r1, r2
    mov.l   @(4,r1), r3
    mov.l   @r1, r0
    cmp/eq  r0, r2
    bf      pm_again
    extu.w  r2, r2
    mov.l   r2, @r4
    rts
    mov.l   r3, @(4,r4)
    .pool

! ============================================================================
! Pages (as probe2.s)
! ============================================================================
text_init:
    ENTER
    li      r1, TEXT
    li      r2, NPAGES * 25 * ROWB // 4
    mov     #0, r0
ti_clr:
    mov.l   r0, @r1
    dt      r2
    bf/s    ti_clr
    add     #4, r1
    mov     #0, r8
ti_page:
    li      r1, args
    mov     r8, r0
    add     #1, r0
    mov.l   r0, @r1
    mov     #NPAGES, r0
    mov.l   r0, @(4,r1)
    li      r4, fmt_title
    li      r5, args
    CALL    rowf
    mov     r8, r4
    mov     #0, r5
    li      r6, C_YELLOW
    mov     #0, r7
    CALL    put_row
    li      r1, page_sub
    mov     r8, r0
    shll2   r0
    mov.l   @(r0,r1), r4
    li      r5, args
    CALL    rowf
    mov     r8, r4
    mov     #1, r5
    li      r6, C_CYAN
    mov     #0, r7
    CALL    put_row
    li      r4, fmt_foot
    li      r5, args
    CALL    rowf
    mov     r8, r4
    mov     #24, r5
    li      r6, C_GREY
    mov     #0, r7
    CALL    put_row
    add     #1, r8
    mov     r8, r0
    cmp/eq  #NPAGES, r0
    bf      ti_page
    LEAVE
    .pool

row_ptr:
    mov     #25, r1
    mul.l   r1, r4
    sts     macl, r0
    add     r5, r0
    mov     #ROWB, r1
    mul.l   r1, r0
    sts     macl, r0
    li      r1, TEXT
    rts
    add     r1, r0
    .pool

put_row:
    ENTER
    mov     r4, r8
    mov     r5, r9
    mov     r6, r10
    tst     r7, r7
    bt      pr_copy
    li      r4, linebuf
    mov     #38, r5
    CALL    cksum_ns
    mov     r0, r4
    mov     #2, r5
    li      r6, linebuf + 38
    CALL    fmt_hex
pr_copy:
    mov     r8, r4
    mov     r9, r5
    CALL    row_ptr
    mov     r0, r1
    li      r2, linebuf
    mov     #40, r3
pr_cp:
    mov.b   @r2+, r0
    mov.b   r0, @r1
    dt      r3
    bf/s    pr_cp
    add     #1, r1
    mov     #0, r0
    mov.b   r0, @r1
    add     #2, r1
    mov.w   r10, @r1
    LEAVE
    .pool

cksum_ns:
    mov     #0, r0
ckn_loop:
    mov.b   @r4+, r2
    extu.b  r2, r2
    mov     r2, r3
    add     #-32, r3
    tst     r3, r3
    bt      ckn_next
    mov     r0, r1
    shll2   r1
    shll2   r1
    shll    r1
    sub     r0, r1
    add     r2, r1
    extu.b  r1, r0
ckn_next:
    dt      r5
    bf      ckn_loop
    rts
    nop

draw_row:
    ENTER
    mov     r5, r9
    CALL    row_ptr
    mov     r0, r8
    mov.b   @r8, r0
    tst     r0, r0
    bt      drw_out
    mov     r8, r1
    add     #42, r1
    mov.w   @r1, r7
    extu.w  r7, r7
    mov     r8, r4
    mov     #0, r5
    mov     r9, r6
    CALL    draw_str
drw_out:
    LEAVE
    .pool

show_page:
    ENTER
    mov     r4, r8
    li      r1, cur_page
    mov.l   r4, @r1
    CALL    clear_fb
    mov     #0, r9
sp_loop:
    mov     r8, r4
    mov     r9, r5
    CALL    draw_row
    add     #1, r9
    mov     r9, r0
    cmp/eq  #25, r0
    bf      sp_loop
    li      r1, INFO
    mov.l   @(28,r1), r0
    add     #1, r0
    mov.l   r0, @(28,r1)
    li      r1, cur_stage
    mov.l   @r1, r4
    CALL    diag_stage
    LEAVE
    .pool

stage_bar:
    li      r1, cur_stage
    mov.l   r4, @r1
    li      r1, INFO
    mov.l   r4, @(36,r1)
    li      r0, diag_stage
    jmp     @r0
    nop
    .pool

reveal:
    ENTER
    CALL    show_page
    li      r8, HOLD_FIELDS
rv_wait:
    CALL    wait_vbl
    bt      rv_out
    dt      r8
    bf      rv_wait
rv_out:
    LEAVE
    .pool

! rowf(r4 = format, r5 = args) -> linebuf; %<w>[.<d>]<D|S|X|A|C> (probe2.s)
rowf:
    ENTER
    mov     r4, r8
    mov     r5, r9
    CALL    clear_line
    li      r10, linebuf
rf_loop:
    mov.b   @r8+, r0
    extu.b  r0, r0
    tst     r0, r0
    bt      rf_done
    cmp/eq  #37, r0
    bt      rf_spec
    mov.b   r0, @r10
    bra     rf_loop
    add     #1, r10
rf_spec:
    mov     #0, r11
    mov     #0, r12
rf_w:
    mov.b   @r8+, r0
    extu.b  r0, r0
    mov     r0, r1
    add     #-48, r1
    mov     #10, r2
    cmp/hs  r2, r1
    bt      rf_nd
    mov     r11, r2
    shll2   r11
    add     r2, r11
    shll    r11
    bra     rf_w
    add     r1, r11
rf_nd:
    cmp/eq  #46, r0
    bf      rf_type
    mov.b   @r8+, r0
    extu.b  r0, r0
    add     #-48, r0
    mov     r0, r12
    mov.b   @r8+, r0
    extu.b  r0, r0
rf_type:
    mov.l   @r9+, r4
    cmp/eq  #88, r0
    bt      rf_hex
    cmp/eq  #65, r0
    bt      rf_str
    cmp/eq  #67, r0
    bt      rf_chr
    cmp/eq  #83, r0
    bt      rf_sgn
    mov     r11, r5
    mov     r12, r6
    mov     r10, r7
    CALL    fmt_udec
    bra     rf_loop
    mov     r0, r10
rf_hex:
    mov     r11, r5
    mov     r10, r6
    CALL    fmt_hex
    bra     rf_loop
    mov     r0, r10
rf_str:
    mov     r10, r5
    mov     r11, r6
    CALL    copy_n
    bra     rf_loop
    add     r11, r10
rf_chr:
    mov     r4, r0
    mov.b   r0, @r10
    bra     rf_loop
    add     #1, r10
rf_sgn:
    mov     #43, r13
    cmp/pz  r4
    bt      rf_sp
    neg     r4, r4
    mov     #45, r13
rf_sp:
    mov     r11, r5
    mov     r12, r6
    mov     r10, r7
    CALL    fmt_udec
    mov     r0, r14
    mov     r10, r1
rf_s1:
    mov.b   @r1, r0
    cmp/eq  #32, r0
    bf      rf_s2
    bra     rf_s1
    add     #1, r1
rf_s2:
    cmp/eq  r10, r1
    bt      rf_sfull
    add     #-1, r1
    mov.b   r13, @r1
    bra     rf_loop
    mov     r14, r10
rf_sfull:
    mov     #35, r0
    mov.b   r0, @r10
    bra     rf_loop
    mov     r14, r10
rf_done:
    LEAVE
    .pool

! emit(r4 = format, r5 = page, r6 = row, r7 = colour): args row with checksum
emit:
    ENTER
    mov     r5, r8
    mov     r6, r9
    mov     r7, r10
    li      r5, args
    CALL    rowf
    mov     r8, r4
    mov     r9, r5
    mov     r10, r6
    mov     #1, r7
    CALL    put_row
    LEAVE
    .pool

emit_plain:
    ENTER
    mov     r5, r8
    mov     r6, r9
    mov     r7, r10
    li      r5, args
    CALL    rowf
    mov     r8, r4
    mov     r9, r5
    mov     r10, r6
    mov     #0, r7
    CALL    put_row
    LEAVE
    .pool

mul64:
    dmulu.l r5, r6
    sts     macl, r1
    sts     mach, r2
    mul.l   r4, r6
    sts     macl, r0
    rts
    add     r2, r0

! ============================================================================
! FPU tests
! ============================================================================
! desc_of(r4 = test) -> r0 = descriptor;  res_of(r4) -> r0 = results
desc_of:
    mov     r4, r0
    shll2   r0
    shll2   r0
    mov     r0, r1
    shll2   r0
    add     r1, r0              ! x 80
    li      r1, tests
    rts
    add     r1, r0
    .pool
res_of:
    mov     r4, r0
    shll8   r0
    shll    r0                  ! x 512
    li      r1, RES_T
    rts
    add     r1, r0
    .pool

! run_test(r4 = test)
run_test:
    ENTER
    mov     r4, r8
    CALL    desc_of
    mov     r0, r9
    mov     r8, r4
    CALL    res_of
    mov     r0, r10
    mov     r10, r1
    li      r2, TRES // 4
    mov     #0, r0
rt_clr:
    mov.l   r0, @r1
    dt      r2
    bf/s    rt_clr
    add     #4, r1
    mov     #-1, r0
    mov.l   r0, @(R_WFIRST,r10)
    mov.l   r0, @(R_BFIRST,r10)
    li      r0, FNV0
    mov.l   r0, @(R_TOTAL,r10)
    li      r1, trap_count
    mov     #0, r0
    mov.l   r0, @r1
    mov     #0, r4              ! blocks = N / B
    mov.l   @(D_N,r9), r5
    mov.l   @(D_B,r9), r6
    CALL    udiv64
    mov     r0, r12
    mov     #0, r11             ! block
    mov     #0, r13             ! k0
rt_blk:
    li      r4, BUF
    mov     r13, r5
    mov.l   @(D_B,r9), r6
    mov     r9, r7
    mov.l   @(D_KERN,r9), r0
    jsr     @r0
    nop
    mov     r9, r4
    mov     r10, r5
    mov     r13, r6
    mov     r11, r7
    CALL    check_block
    mov.l   @(D_B,r9), r0
    add     r0, r13
    add     #1, r11
    cmp/eq  r12, r11
    bf      rt_blk
    li      r1, trap_count
    mov.l   @r1, r0
    mov.l   r0, @(R_TRAPS,r10)
    mov.l   @(R_WBAD,r10), r1
    mov.l   @(R_BBAD,r10), r2
    or      r2, r1
    or      r0, r1
    tst     r1, r1
    movt    r0
    mov.l   r0, @(R_PASS,r10)
    LEAVE
    .pool

! check_block(r4 = desc, r5 = res, r6 = k0, r7 = block)
check_block:
    ENTER
    mov     r4, r8
    mov     r5, r9
    mov     r6, r11
    mov     r7, r12
    li      r1, BUF
    mov.l   @(D_B,r8), r2
    li      r3, FNVP
    li      r10, FNV0
cb_h:
    mov.l   @r1+, r0
    xor     r0, r10
    mul.l   r3, r10
    dt      r2
    bf/s    cb_h
    sts     macl, r10
    mov.l   @(R_TOTAL,r9), r0
    xor     r10, r0
    mul.l   r3, r0
    sts     macl, r0
    mov.l   r0, @(R_TOTAL,r9)
    mov.l   @(D_BLK,r8), r1
    mov     r12, r0
    shll2   r0
    mov.l   @(r0,r1), r2
    cmp/eq  r2, r10
    bt      cb_words
    mov.l   @(R_BBAD,r9), r0
    add     #1, r0
    mov.l   r0, @(R_BBAD,r9)
    mov.l   @(R_BFIRST,r9), r0
    cmp/eq  #-1, r0
    bf      cb_words
    mov.l   r12, @(R_BFIRST,r9)
    mov.l   r10, @(R_BHW,r9)
    mov.l   r2, @(R_BEX,r9)
cb_words:
    mov.l   @(D_NFULL,r8), r13
    cmp/hs  r13, r11
    bt      cb_out
    mov.l   @(D_B,r8), r0
    add     r11, r0             ! k0 + B
    cmp/hi  r13, r0
    bt      cb_e
    mov     r0, r13             ! end = min(k0 + B, nfull)
cb_e:
    li      r14, BUF
cb_w:
    mov.l   @r14+, r4           ! hardware
    mov.l   @(D_MASK,r8), r0
    and     r11, r0
    mov     r0, r1              ! table index
    shll2   r0
    mov.l   @(D_EXP,r8), r2
    mov.l   @(r0,r2), r5        ! expected (RN table)
    mov.l   @(D_RZ,r8), r2
    tst     r2, r2
    bt      cb_cmp
    mov     r1, r0
    shlr2   r0
    shlr2   r0
    shlr    r0
    shll2   r0
    mov.l   @(r0,r2), r3        ! RZ bits
    mov     r1, r0
    and     #31, r0
    neg     r0, r0
    shld    r0, r3
    mov     r3, r0
    and     #1, r0
    sub     r0, r5              ! RZ = RN - bit
cb_cmp:
    cmp/eq  r4, r5
    bt      cb_next
    mov     r11, r6
    mov     r9, r7
    CALL    mismatch
cb_next:
    add     #1, r11
    cmp/hs  r13, r11
    bf      cb_w
cb_out:
    LEAVE
    .pool

! mismatch(r4 = hw, r5 = expected, r6 = k, r7 = res)
mismatch:
    mov.l   @(R_WBAD,r7), r0
    add     #1, r0
    mov.l   r0, @(R_WBAD,r7)
    mov.l   @(R_WFIRST,r7), r0
    cmp/eq  #-1, r0
    bf      mm_mod
    mov.l   r6, @(R_WFIRST,r7)
    mov.l   r4, @(R_WHW,r7)
    mov.l   r5, @(R_WEX,r7)
mm_mod:
    mov     r6, r0
    and     #7, r0
    shll2   r0
    mov     r7, r1
    add     #R_MOD8, r1
    mov.l   @(r0,r1), r2
    add     #1, r2
    mov.l   r2, @(r0,r1)
    mov     r7, r1
    add     #R_LN, r1
    mov.l   @r1, r0
    cmp/eq  #LISTMAX, r0
    bt      mm_out
    mov     r0, r2
    add     #1, r2
    mov.l   r2, @r1
    mov     r0, r2
    shll    r0
    add     r2, r0
    shll2   r0                  ! x 12
    add     #R_LIST - R_LN, r1
    add     r0, r1
    mov.l   r6, @r1
    mov.l   r4, @(4,r1)
    mov.l   r5, @(8,r1)
mm_out:
    rts
    nop

! input_of(r4 = desc, r5 = k) -> r0: the input behind output word k
input_of:
    mov.l   @(D_KIND,r4), r0
    cmp/eq  #1, r0
    bt      io_fsca
    cmp/eq  #2, r0
    bt      io_rra14
    cmp/eq  #3, r0
    bt      io_rraall
    cmp/eq  #4, r0
    bt      io_vec
    rts
    mov     r5, r0
io_fsca:
    li      r1, 0x10000
    cmp/hs  r1, r5
    bf/s    io_f1
    mov     r5, r0
    li      r1, 0x4000
    sub     r1, r0
    extu.w  r0, r0
io_f1:
    rts
    nop
io_rra14:
    li      r0, 0x3F800000
    rts
    add     r5, r0
io_rraall:
    li      r1, 130000
    mul.l   r1, r5
    sts     macl, r0
    li      r1, 12347
    mul.l   r1, r5
    sts     macl, r2
    li      r1, 0x7FFF
    and     r1, r2
    add     r2, r0
    li      r1, 0x00800000
    rts
    add     r1, r0
io_vec:
    mov.l   @(D_WPV,r4), r1
    neg     r1, r1
    mov     r5, r0
    rts
    shld    r1, r0
    .pool

! ---- kernels: (r4 = out, r5 = k0, r6 = words, r7 = desc) ----
! PRNG (xorshift32 in r14) and operands, as probe3_expect.c
rnd:
    mov     r14, r1
    shll8   r1
    shll2   r1
    shll2   r1
    shll    r1
    xor     r1, r14
    mov     r14, r1
    shlr16  r1
    shlr    r1
    xor     r1, r14
    mov     r14, r1
    shll2   r1
    shll2   r1
    shll    r1
    xor     r1, r14
    rts
    mov     r14, r0

! opnd(r4 = exponent base) -> r0; clobbers r1, r2
opnd:
    sts.l   pr, @-r15
    bsr     rnd
    nop
    lds.l   @r15+, pr
    shlr16  r0
    shlr8   r0
    shlr2   r0
    shlr2   r0
    shlr    r0
    tst     #3, r0
    li      r2, 0x007FFFFF
    bf      op_full
    li      r2, 0x007FF000
op_full:
    mov     r14, r1
    and     r2, r1
    mov     r14, r0
    shlr16  r0
    shlr8   r0
    and     #31, r0
    add     r4, r0
    shll16  r0
    shll8   r0
    shlr    r0
    or      r1, r0
    cmp/pz  r14
    bt      op_pos
    li      r1, 0x80000000
    or      r1, r0
op_pos:
    rts
    nop
    .pool

k_fsca:
    ENTER
    mov.l   @(D_P1,r7), r0
    lds     r0, fpscr
    tst     r5, r5
    bf      kf_cos
    mov     #0, r1
kf_s:
    lds     r1, fpul
    fsca    fpul, dr0
    fmov.s  fr0, @r4
    add     #4, r4
    dt      r6
    bf/s    kf_s
    add     #1, r1
    bra     kf_out
    nop
kf_cos:
    li      r1, 0xFFFFC000      ! cos of (j - 0x4000) = sin of j
kf_c:
    mov     r1, r0
    extu.w  r0, r0
    lds     r0, fpul
    fsca    fpul, dr0
    fmov.s  fr1, @r4
    add     #4, r4
    dt      r6
    bf/s    kf_c
    add     #1, r1
kf_out:
    li      r0, FPSCR_STD
    lds     r0, fpscr
    LEAVE
    .pool

k_rra14:
    ENTER
    mov.l   @(D_P1,r7), r0
    lds     r0, fpscr
    li      r1, 0x3F800000
    add     r5, r1
kr_l:
    lds     r1, fpul
    fsts    fpul, fr0
    fsrra   fr0
    fmov.s  fr0, @r4
    add     #4, r4
    dt      r6
    bf/s    kr_l
    add     #1, r1
    li      r0, FPSCR_STD
    lds     r0, fpscr
    LEAVE
    .pool

k_rraall:
    ENTER
    mov.l   @(D_P1,r7), r0
    lds     r0, fpscr
    mov     r5, r8
    li      r9, 130000
    li      r10, 12347
    li      r11, 0x7FFF
    li      r12, 0x00800000
ka_l:
    mul.l   r9, r8
    sts     macl, r1
    mul.l   r10, r8
    sts     macl, r2
    and     r11, r2
    add     r2, r1
    add     r12, r1
    lds     r1, fpul
    fsts    fpul, fr0
    fsrra   fr0
    fmov.s  fr0, @r4
    add     #4, r4
    dt      r6
    bf/s    ka_l
    add     #1, r8
    li      r0, FPSCR_STD
    lds     r0, fpscr
    LEAVE
    .pool

! FIPR FV0, FV4 -> FR7: FV0 from base P3 & 0xFF, FV4 from base P3 >> 8
k_fipr:
    ENTER
    mov.l   @(D_P1,r7), r0
    lds     r0, fpscr
    li      r1, prng
    mov.l   @r1, r14
    tst     r5, r5
    bf      kp_go
    mov.l   @(D_P2,r7), r14
kp_go:
    mov.l   @(D_P3,r7), r8
    mov     r8, r9
    extu.b  r8, r8
    shlr8   r9
    extu.b  r9, r9
    mov     r4, r10
    mov     r6, r11
kp_l:
    li      r12, tmpv
    mov     #4, r13
kp_a:
    bsr     opnd
    mov     r8, r4
    mov.l   r0, @r12
    dt      r13
    bf/s    kp_a
    add     #4, r12
    mov     #4, r13
kp_b:
    bsr     opnd
    mov     r9, r4
    mov.l   r0, @r12
    dt      r13
    bf/s    kp_b
    add     #4, r12
    li      r12, tmpv
    fmov.s  @r12+, fr0
    fmov.s  @r12+, fr1
    fmov.s  @r12+, fr2
    fmov.s  @r12+, fr3
    fmov.s  @r12+, fr4
    fmov.s  @r12+, fr5
    fmov.s  @r12+, fr6
    fmov.s  @r12+, fr7
    fipr    fv0, fv4
    fmov.s  fr7, @r10
    add     #4, r10
    dt      r11
    bf      kp_l
    li      r1, prng
    mov.l   r14, @r1
    li      r0, FPSCR_STD
    lds     r0, fpscr
    LEAVE
    .pool

! FTRV XMTRX, FV0: 16 matrix operands (XF0..XF15) then 4 vector operands
k_ftrv:
    ENTER
    mov.l   @(D_P1,r7), r0
    lds     r0, fpscr
    li      r1, prng
    mov.l   @r1, r14
    tst     r5, r5
    bf      kt_go
    mov.l   @(D_P2,r7), r14
kt_go:
    mov.l   @(D_P3,r7), r8
    extu.b  r8, r8
    mov     r4, r10
    mov     r6, r11
    shlr2   r11                 ! vectors
kt_l:
    li      r12, tmpv
    mov     #20, r13
kt_g:
    bsr     opnd
    mov     r8, r4
    mov.l   r0, @r12
    dt      r13
    bf/s    kt_g
    add     #4, r12
    li      r12, tmpv
    frchg
    fmov.s  @r12+, fr0
    fmov.s  @r12+, fr1
    fmov.s  @r12+, fr2
    fmov.s  @r12+, fr3
    fmov.s  @r12+, fr4
    fmov.s  @r12+, fr5
    fmov.s  @r12+, fr6
    fmov.s  @r12+, fr7
    fmov.s  @r12+, fr8
    fmov.s  @r12+, fr9
    fmov.s  @r12+, fr10
    fmov.s  @r12+, fr11
    fmov.s  @r12+, fr12
    fmov.s  @r12+, fr13
    fmov.s  @r12+, fr14
    fmov.s  @r12+, fr15
    frchg
    fmov.s  @r12+, fr0
    fmov.s  @r12+, fr1
    fmov.s  @r12+, fr2
    fmov.s  @r12+, fr3
    ftrv    xmtrx, fv0
    fmov.s  fr0, @r10
    add     #4, r10
    fmov.s  fr1, @r10
    add     #4, r10
    fmov.s  fr2, @r10
    add     #4, r10
    fmov.s  fr3, @r10
    add     #4, r10
    dt      r11
    bf      kt_l
    li      r1, prng
    mov.l   r14, @r1
    li      r0, FPSCR_STD
    lds     r0, fpscr
    LEAVE
    .pool

! plain operations, 8 words per set: a + b, a - b, a * b, a / b, sqrt |a|,
! a * b + c (FMAC), FLOAT (r >> (r & 31)), FTRC x
k_basic:
    ENTER
    mov.l   @(D_P1,r7), r0
    lds     r0, fpscr
    li      r1, prng
    mov.l   @r1, r14
    tst     r5, r5
    bf      kb_go
    mov.l   @(D_P2,r7), r14
kb_go:
    mov     r4, r10
    mov     r6, r11
    shlr2   r11
    shlr    r11                 ! sets
kb_l:
    li      r12, tmpv
    bsr     opnd
    mov     #112, r4
    mov.l   r0, @r12
    bsr     opnd
    mov     #112, r4
    mov.l   r0, @(4,r12)
    bsr     opnd
    mov     #112, r4
    mov.l   r0, @(8,r12)
    bsr     rnd
    nop
    mov.l   r0, @(12,r12)
    li      r4, 128
    bsr     opnd
    nop
    mov.l   r0, @(16,r12)
    fmov.s  @r12+, fr0          ! a
    fmov.s  @r12+, fr1          ! b
    fmov.s  @r12+, fr2          ! c
    fmov    fr0, fr4
    fadd    fr1, fr4
    fmov.s  fr4, @r10
    add     #4, r10
    fmov    fr0, fr4
    fsub    fr1, fr4
    fmov.s  fr4, @r10
    add     #4, r10
    fmov    fr0, fr4
    fmul    fr1, fr4
    fmov.s  fr4, @r10
    add     #4, r10
    fmov    fr0, fr4
    fdiv    fr1, fr4
    fmov.s  fr4, @r10
    add     #4, r10
    li      r12, tmpv
    mov.l   @r12, r0
    li      r1, 0x7FFFFFFF
    and     r1, r0
    lds     r0, fpul
    fsts    fpul, fr4
    fsqrt   fr4
    fmov.s  fr4, @r10
    add     #4, r10
    fmov    fr2, fr4
    fmac    fr0, fr1, fr4
    fmov.s  fr4, @r10
    add     #4, r10
    mov.l   @(12,r12), r1
    mov     r1, r0
    and     #31, r0
    neg     r0, r0
    shad    r0, r1
    lds     r1, fpul
    float   fpul, fr4
    fmov.s  fr4, @r10
    add     #4, r10
    mov.l   @(16,r12), r0
    lds     r0, fpul
    fsts    fpul, fr5
    ftrc    fr5, fpul
    sts     fpul, r0
    mov.l   r0, @r10
    add     #4, r10
    dt      r11
    bt      kb_end
    bra     kb_l
    nop
kb_end:
    li      r1, prng
    mov.l   r14, @r1
    li      r0, FPSCR_STD
    lds     r0, fpscr
    LEAVE
    .pool

! case records (48 bytes: op, fpscr, in[8], nout, matrix); P4 = 1: the
! FPSCR after the operation is recorded after the result words
k_cases:
    ENTER
    mov     r4, r10
    mov.l   @(D_P2,r7), r8
    mov.l   @(D_P3,r7), r11
    mov.l   @(D_P4,r7), r12
kc_l:
    mov.l   @r8, r0
    cmp/eq  #1, r0
    bf      kc_ld
    mov.l   @(44,r8), r1        ! FTRV: the matrix into XF0..XF15
    shll2   r1
    shll2   r1
    shll2   r1
    li      r2, matrices
    add     r2, r1
    frchg
    fmov.s  @r1+, fr0
    fmov.s  @r1+, fr1
    fmov.s  @r1+, fr2
    fmov.s  @r1+, fr3
    fmov.s  @r1+, fr4
    fmov.s  @r1+, fr5
    fmov.s  @r1+, fr6
    fmov.s  @r1+, fr7
    fmov.s  @r1+, fr8
    fmov.s  @r1+, fr9
    fmov.s  @r1+, fr10
    fmov.s  @r1+, fr11
    fmov.s  @r1+, fr12
    fmov.s  @r1+, fr13
    fmov.s  @r1+, fr14
    fmov.s  @r1+, fr15
    frchg
kc_ld:
    mov     r8, r1
    add     #8, r1
    fmov.s  @r1+, fr0
    fmov.s  @r1+, fr1
    fmov.s  @r1+, fr2
    fmov.s  @r1+, fr3
    fmov.s  @r1+, fr4
    fmov.s  @r1+, fr5
    fmov.s  @r1+, fr6
    fmov.s  @r1+, fr7
    mov.l   @(8,r8), r0
    lds     r0, fpul
    mov.l   @(4,r8), r9
    mov.l   @r8, r0
    shll2   r0
    li      r1, kc_tab
    mov.l   @(r0,r1), r1
    jmp     @r1
    nop
kc_fipr:
    lds     r9, fpscr
    fipr    fv0, fv4
    sts     fpscr, r13
    bra     kc_o7
    nop
kc_ftrv:
    lds     r9, fpscr
    ftrv    xmtrx, fv0
    sts     fpscr, r13
    bra     kc_o0123
    nop
kc_fsca:
    lds     r9, fpscr
    fsca    fpul, dr0
    sts     fpscr, r13
    bra     kc_o01
    nop
kc_fsrra:
    lds     r9, fpscr
    fsrra   fr0
    sts     fpscr, r13
    bra     kc_o0
    nop
kc_fadd:
    lds     r9, fpscr
    fadd    fr1, fr0
    sts     fpscr, r13
    bra     kc_o0
    nop
kc_fsub:
    lds     r9, fpscr
    fsub    fr1, fr0
    sts     fpscr, r13
    bra     kc_o0
    nop
kc_fmul:
    lds     r9, fpscr
    fmul    fr1, fr0
    sts     fpscr, r13
    bra     kc_o0
    nop
kc_fdiv:
    lds     r9, fpscr
    fdiv    fr1, fr0
    sts     fpscr, r13
    bra     kc_o0
    nop
kc_fsqrt:
    lds     r9, fpscr
    fsqrt   fr0
    sts     fpscr, r13
    bra     kc_o0
    nop
kc_fmac:
    lds     r9, fpscr
    fmac    fr0, fr1, fr2
    sts     fpscr, r13
    bra     kc_o2
    nop
kc_float:
    lds     r9, fpscr
    float   fpul, fr0
    sts     fpscr, r13
    bra     kc_o0
    nop
kc_ftrc:
    lds     r9, fpscr
    ftrc    fr0, fpul
    sts     fpscr, r13
    sts     fpul, r0
    mov.l   r0, @r10
    bra     kc_tail
    add     #4, r10
kc_o7:
    fmov.s  fr7, @r10
    bra     kc_tail
    add     #4, r10
kc_o0123:
    fmov.s  fr0, @r10
    add     #4, r10
    fmov.s  fr1, @r10
    add     #4, r10
kc_o23:
    fmov.s  fr2, @r10
    add     #4, r10
    fmov.s  fr3, @r10
    bra     kc_tail
    add     #4, r10
kc_o01:
    fmov.s  fr0, @r10
    add     #4, r10
    fmov.s  fr1, @r10
    bra     kc_tail
    add     #4, r10
kc_o0:
    fmov.s  fr0, @r10
    bra     kc_tail
    add     #4, r10
kc_o2:
    fmov.s  fr2, @r10
    add     #4, r10
kc_tail:
    li      r0, FPSCR_STD
    lds     r0, fpscr
    tst     r12, r12
    bt      kc_nf
    mov.l   r13, @r10
    add     #4, r10
kc_nf:
    add     #48, r8
    dt      r11
    bt      kc_end
    bra     kc_l
    nop
kc_end:
    LEAVE
    .pool
    .align 4
kc_tab:
    .long kc_fipr, kc_ftrv, kc_fsca, kc_fsrra, kc_fadd, kc_fsub, kc_fmul, kc_fdiv
    .long kc_fsqrt, kc_fmac, kc_float, kc_ftrc

! ============================================================================
! Result pages
! ============================================================================
! sum_row(r4 = test): summary page row 2 + test
sum_row:
    ENTER
    mov     r4, r8
    CALL    desc_of
    mov     r0, r9
    mov     r8, r4
    CALL    res_of
    mov     r0, r10
    li      r11, args
    mov.l   r8, @r11
    mov     r9, r0
    add     #D_NAME, r0
    mov.l   r0, @(4,r11)
    mov.l   @(R_PASS,r10), r0
    tst     r0, r0
    li      r1, str_fail
    li      r12, C_RED
    bt      sr_f
    li      r1, str_pass
    li      r12, C_GREEN
sr_f:
    mov.l   r1, @(8,r11)
    mov.l   @(R_TOTAL,r10), r0
    mov.l   r0, @(12,r11)
    mov.l   @(R_WBAD,r10), r0
    mov.l   r0, @(16,r11)
    mov.l   @(R_BBAD,r10), r0
    mov.l   r0, @(20,r11)
    li      r4, fmt_sum
    mov     #PG_SUM, r5
    mov     r8, r6
    add     #2, r6
    mov     r12, r7
    CALL    emit
    LEAVE
    .pool

! det_rows(r4 = test): two rows on PG_DET1 (tests 0-7) or PG_DET2 (8-15)
det_rows:
    ENTER
    mov     r4, r8
    CALL    desc_of
    mov     r0, r9
    mov     r8, r4
    CALL    res_of
    mov     r0, r10
    mov     #PG_DET1, r13
    mov     r8, r14
    mov     #8, r0
    cmp/hs  r0, r14
    bf      dr_p
    mov     #PG_DET2, r13
    add     #-8, r14
dr_p:
    shll    r14
    add     #2, r14             ! row A
    li      r11, args
    mov.l   r8, @r11
    mov     r9, r0
    add     #D_NAME, r0
    mov.l   r0, @(4,r11)
    mov.l   @(R_WBAD,r10), r0
    tst     r0, r0
    bf      dr_wbad
    mov.l   @(R_TRAPS,r10), r0
    mov.l   r0, @(8,r11)
    li      r4, fmt_da_ok
    bra     dr_a
    nop
dr_wbad:
    mov.l   @(R_WFIRST,r10), r0
    mov.l   r0, @(8,r11)
    mov.l   @(R_TRAPS,r10), r0
    mov.l   r0, @(12,r11)
    li      r4, fmt_da_bad
dr_a:
    mov     r13, r5
    mov     r14, r6
    li      r7, C_WHITE
    CALL    emit
    ! row B
    mov.l   @(R_WBAD,r10), r0
    tst     r0, r0
    bt      dr_blk
    mov     r9, r4
    mov.l   @(R_WFIRST,r10), r5
    CALL    input_of
    li      r11, args
    mov.l   r0, @r11
    mov.l   @(R_WHW,r10), r0
    mov.l   r0, @(4,r11)
    mov.l   @(R_WEX,r10), r0
    mov.l   r0, @(8,r11)
    li      r4, fmt_db_w
    bra     dr_b
    nop
dr_blk:
    mov.l   @(R_BBAD,r10), r0
    tst     r0, r0
    bt      dr_ok
    li      r11, args
    mov.l   @(R_BFIRST,r10), r0
    mov.l   r0, @r11
    mov.l   @(R_BHW,r10), r0
    mov.l   r0, @(4,r11)
    mov.l   @(R_BEX,r10), r0
    mov.l   r0, @(8,r11)
    li      r4, fmt_db_b
    bra     dr_b
    nop
dr_ok:
    li      r4, fmt_db_ok
dr_b:
    mov     r13, r5
    mov     r14, r6
    add     #1, r6
    li      r7, C_WHITE
    CALL    emit
    LEAVE
    .pool

! list_page(r4 = test, r5 = page): its first 21 wrong words
list_page:
    ENTER
    mov     r5, r13
    CALL    res_of
    mov     r0, r10
    mov     r10, r1
    add     #R_LN, r1
    mov.l   @r1, r12
    mov     #21, r0
    cmp/hi  r0, r12
    bf      lp_n
    mov     #21, r12
lp_n:
    tst     r12, r12
    bf      lp_go
    li      r4, fmt_lst_none
    mov     r13, r5
    mov     #2, r6
    li      r7, C_GREEN
    CALL    emit
    bra     lp_tot
    nop
lp_go:
    mov     r10, r9
    add     #R_LIST, r9
    mov     #2, r8
lp_l:
    li      r11, args
    mov.l   @r9, r0
    mov.l   r0, @r11
    mov.l   @(4,r9), r0
    mov.l   r0, @(4,r11)
    mov.l   @(8,r9), r0
    mov.l   r0, @(8,r11)
    li      r4, fmt_lst
    mov     r13, r5
    mov     r8, r6
    li      r7, C_WHITE
    CALL    emit
    add     #12, r9
    add     #1, r8
    dt      r12
    bf      lp_l
lp_tot:
    li      r11, args
    mov.l   @(R_WBAD,r10), r0
    mov.l   r0, @r11
    li      r4, fmt_lst_tot
    mov     r13, r5
    mov     #23, r6
    li      r7, C_YELLOW
    CALL    emit
    LEAVE
    .pool

! basic_rows(r4 = test, r5 = row, r6 = "RN"/"RZ"): wrong words by operation
basic_rows:
    ENTER
    mov     r5, r8
    mov     r6, r9
    CALL    res_of
    mov     r0, r10
    add     #R_MOD8, r10
    li      r11, args
    mov.l   r9, @r11
    mov.l   @r10, r0
    mov.l   r0, @(4,r11)
    mov.l   @(4,r10), r0
    mov.l   r0, @(8,r11)
    mov.l   @(8,r10), r0
    mov.l   r0, @(12,r11)
    mov.l   @(12,r10), r0
    mov.l   r0, @(16,r11)
    li      r4, fmt_bas1
    mov     #PG_DET2, r5
    mov     r8, r6
    li      r7, C_WHITE
    CALL    emit
    li      r11, args
    mov.l   r9, @r11
    mov.l   @(16,r10), r0
    mov.l   r0, @(4,r11)
    mov.l   @(20,r10), r0
    mov.l   r0, @(8,r11)
    mov.l   @(24,r10), r0
    mov.l   r0, @(12,r11)
    mov.l   @(28,r10), r0
    mov.l   r0, @(16,r11)
    li      r4, fmt_bas2
    mov     #PG_DET2, r5
    mov     r8, r6
    add     #1, r6
    li      r7, C_WHITE
    CALL    emit
    LEAVE
    .pool

result_pages:
    ENTER
    mov     #0, r8
    mov     #0, r9              ! passes
    mov     #0, r10             ! traps
rp_l:
    mov     r8, r4
    CALL    det_rows
    mov     r8, r4
    CALL    res_of
    mov.l   @(R_PASS,r0), r1
    add     r1, r9
    mov.l   @(R_TRAPS,r0), r1
    add     r1, r10
    add     #1, r8
    mov     r8, r0
    cmp/eq  #NTESTS, r0
    bf      rp_l
    li      r11, args
    mov.l   r9, @r11
    mov     #NTESTS, r0
    sub     r9, r0
    mov.l   r0, @(4,r11)
    mov.l   r10, @(8,r11)
    li      r4, fmt_sum_tot
    mov     #PG_SUM, r5
    mov     #NTESTS + 3, r6
    li      r7, C_YELLOW
    CALL    emit
    li      r4, fmt_sum_note
    mov     #PG_SUM, r5
    mov     #NTESTS + 4, r6
    li      r7, C_GREY
    CALL    emit_plain
    li      r4, fmt_bas_h
    mov     #PG_DET2, r5
    mov     #18, r6
    li      r7, C_CYAN
    CALL    emit_plain
    mov     #T_BASIC_RN, r4
    mov     #19, r5
    li      r6, str_rn
    CALL    basic_rows
    mov     #T_BASIC_RZ, r4
    mov     #21, r5
    li      r6, str_rz
    CALL    basic_rows
    mov     #T_SPECIAL, r4
    mov     #PG_SPEC, r5
    CALL    list_page
    mov     #T_EDGE, r4
    mov     #PG_EDGE, r5
    CALL    list_page
    LEAVE
    .pool

! ============================================================================
! Clock: CPU cycles (performance counter 1), TMU0 and vblanks across
! CLOCK_SECS whole AICA RTC seconds (probe2.s's clock test, plus the counter)
! ============================================================================
! RES_CLK as probe2.s (+0 .. +80), plus +84/+88 counter at the first edge,
! +92/+96 at the last, +100 CPU cycles per RTC second, +104 CPU cycles per
! TMU0 tick x 10^4
clock_test:
    ENTER
    li      r8, RES_CLK
    mov     r8, r1
    mov     #32, r2
    mov     #0, r0
ct_clr:
    mov.l   r0, @r1
    dt      r2
    bf/s    ct_clr
    add     #4, r1
    mov     #-1, r0
    mov.l   r0, @(32,r8)
    li      r9, TCNT0
    li      r10, RTC_LO
    li      r12, ISTNRM
ct_s0:
    mov.l   @r10, r11
    extu.w  r11, r11
    mov.l   @r10, r0
    extu.w  r0, r0
    cmp/eq  r11, r0
    bf      ct_s0
    mov.l   @r9, r13
    li      r14, 3 * TICKS_S
ct_w0:
    mov.l   @r10, r0
    extu.w  r0, r0
    cmp/eq  r11, r0
    bf      ct_e0
ct_w0t:
    mov.l   @r9, r1
    mov     r13, r2
    sub     r1, r2
    cmp/hs  r14, r2
    bf      ct_w0
    mov     #1, r0
    bra     ct_out
    mov.l   r0, @r8
ct_e0:
    mov     r0, r2
    mov.l   @r10, r0
    extu.w  r0, r0
    cmp/eq  r2, r0
    bf      ct_w0t
    mov.l   @r9, r1             ! t0
    mov     r0, r7
    mov     r1, r6
    li      r4, RES_CLK + 84
    CALL    pm_read
    mov     r6, r1
    mov     r7, r0
    mov.l   r1, @(48,r8)
    mov.l   r1, @(52,r8)
    mov     r0, r11
    mov.l   r0, @(8,r8)
    li      r1, RTC_HI
    mov.l   @r1, r1
    extu.w  r1, r1
    mov.l   r1, @(4,r8)
    mov     #8, r0
    mov.l   r0, @r12
    li      r13, (CLOCK_SECS + 5) * TICKS_S
    li      r14, CLOCK_SECS
ct_loop:
    mov.l   @r12, r0
    tst     #8, r0
    bt      ct_rtc
    mov     #8, r0
    mov.l   r0, @r12
    mov.l   @r9, r1
    mov.l   @(40,r8), r0
    tst     r0, r0
    bf      ct_v1
    mov.l   r1, @(56,r8)
ct_v1:
    add     #1, r0
    mov.l   r0, @(40,r8)
    mov.l   r1, @(60,r8)
ct_rtc:
    mov.l   @r10, r0
    extu.w  r0, r0
    cmp/eq  r11, r0
    bf      ct_chg
    mov.l   @r9, r1
    mov.l   @(48,r8), r0
    sub     r1, r0
    cmp/hs  r13, r0
    bf      ct_loop
    mov     r8, r3
    add     #64, r3
    mov.l   r1, @r3
    mov     #2, r0
    bra     ct_fin
    mov.l   r0, @r8
ct_chg:
    mov     r0, r2
    mov.l   @r10, r0
    extu.w  r0, r0
    cmp/eq  r2, r0
    bt      ct_edge
    mov.l   @(24,r8), r0
    add     #1, r0
    bra     ct_loop
    mov.l   r0, @(24,r8)
ct_edge:
    mov.l   @r9, r1             ! t
    mov     r0, r7
    mov     r1, r6
    li      r4, RES_CLK + 92
    CALL    pm_read
    mov     r6, r1
    mov     r7, r0
    mov.l   @(52,r8), r3
    mov.l   r1, @(52,r8)
    sub     r1, r3
    mov     r0, r2
    sub     r11, r2
    extu.w  r2, r2
    mov     r0, r11
    mov.l   @(16,r8), r0
    add     #1, r0
    mov.l   r0, @(16,r8)
    mov     r2, r0
    cmp/eq  #1, r0
    bt      ct_one
    mov.l   @(20,r8), r0
    add     #1, r0
    bra     ct_sec
    mov.l   r0, @(20,r8)
ct_one:
    mov.l   @(32,r8), r0
    cmp/hs  r0, r3
    bt      ct_nmin
    mov.l   r3, @(32,r8)
ct_nmin:
    mov.l   @(36,r8), r0
    cmp/hi  r0, r3
    bf      ct_sec
    mov.l   r3, @(36,r8)
ct_sec:
    mov.l   @(8,r8), r0
    mov     r11, r2
    sub     r0, r2
    extu.w  r2, r2
    mov.l   r2, @(12,r8)
    mov     r8, r3
    add     #64, r3
    mov.l   r1, @r3
    cmp/hs  r14, r2
    bt      ct_fin
    mov     r2, r4
    CALL    clock_progress
    bra     ct_loop
    nop
ct_fin:
    mov.l   @(48,r8), r0
    mov     r8, r1
    add     #64, r1
    mov.l   @r1, r1
    sub     r1, r0
    mov.l   r0, @(28,r8)
    mov.l   @(12,r8), r6
    tst     r6, r6
    bt      ct_out
    mov     #10, r1
    dmulu.l r0, r1
    sts     mach, r4
    sts     macl, r5
    CALL    udiv64
    mov     r8, r9
    add     #64, r9
    mov.l   r0, @(4,r9)
    mov     r0, r10
    li      r1, 125000000
    mov     r10, r4
    sub     r1, r4
    mov     #0, r11
    cmp/pz  r4
    bt      ct_pp
    neg     r4, r4
    mov     #1, r11
ct_pp:
    shll    r4
    mov     r4, r5
    mov     #0, r4
    mov     #25, r6
    CALL    udiv64
    tst     r11, r11
    bt      ct_pp2
    neg     r0, r0
ct_pp2:
    mov.l   r0, @(8,r9)
    ! CPU cycles (performance counter) per RTC second and per TMU0 tick
    mov     r8, r1
    add     #84, r1
    mov.l   @r1, r2
    mov.l   @(4,r1), r3
    mov.l   @(8,r1), r4
    mov.l   @(12,r1), r5
    clrt
    subc    r3, r5
    subc    r2, r4
    mov     r4, r13
    mov     r5, r14
    mov.l   @(12,r8), r6
    cmp/hs  r6, r4
    bt      ct_pm_skip
    CALL    udiv64
    mov.l   r0, @(36,r9)        ! +100
    mov     r13, r4
    mov     r14, r5
    li      r6, 10000
    CALL    mul64
    mov     r0, r4
    mov     r1, r5
    mov.l   @(28,r8), r6
    tst     r6, r6
    bt      ct_pm_skip
    cmp/hs  r6, r4
    bt      ct_pm_skip
    CALL    udiv64
    mov.l   r0, @(40,r9)        ! +104
ct_pm_skip:
    mov.l   @(40,r8), r12
    mov     #2, r0
    cmp/hs  r0, r12
    bf      ct_out
    add     #-1, r12
    mov.l   @(56,r8), r0
    mov.l   @(60,r8), r1
    sub     r1, r0
    mov.l   r0, @(44,r8)
    mov     r0, r13
    dmulu.l r12, r10
    sts     mach, r4
    sts     macl, r5
    li      r6, 1000
    CALL    mul64
    mov     r0, r4
    mov     r1, r5
    mov     r13, r6
    CALL    udiv64
    mov.l   r0, @(12,r9)
    li      r1, 125000000
    dmulu.l r12, r1
    sts     mach, r4
    sts     macl, r5
    li      r6, 1000
    CALL    mul64
    mov     r0, r4
    mov     r1, r5
    mov     r13, r6
    CALL    udiv64
    mov.l   r0, @(16,r9)
ct_out:
    LEAVE
    .pool

clock_progress:
    ENTER
    li      r1, args
    mov.l   r4, @r1
    li      r0, CLOCK_SECS
    mov.l   r0, @(4,r1)
    li      r4, fmt_progress
    mov     #PG_CLOCK, r5
    mov     #20, r6
    li      r7, C_ORANGE
    CALL    emit_plain
    mov     #PG_CLOCK, r4
    mov     #20, r5
    CALL    draw_row
    LEAVE
    .pool

clock_page_head:
    ENTER
    mov     #0, r4
    CALL    clock_progress
    li      r4, fmt_clk_wait
    li      r5, args
    CALL    rowf
    mov     #PG_CLOCK, r4
    mov     #21, r5
    li      r6, C_GREY
    mov     #0, r7
    CALL    put_row
    LEAVE
    .pool

! clock_row(r4 = format, r5 = row, r6 = colour, r7 = value)
clock_row:
    li      r1, args
    mov.l   r7, @r1
    mov     r6, r7
    mov     r5, r6
    mov     #PG_CLOCK, r5
    li      r0, emit
    jmp     @r0
    nop
    .pool

clock_page:
    ENTER
    li      r8, RES_CLK
    li      r9, RES_CLK + 64
    li      r10, args
    mov.l   @(4,r8), r0
    mov.l   r0, @r10
    mov.l   @(8,r8), r0
    mov.l   r0, @(4,r10)
    mov.l   @(12,r8), r0
    mov.l   r0, @(8,r10)
    li      r4, fmt_clk1
    mov     #PG_CLOCK, r5
    mov     #3, r6
    li      r7, C_WHITE
    CALL    emit
    mov.l   @(16,r8), r0
    mov.l   r0, @r10
    mov.l   @(20,r8), r0
    mov.l   r0, @(4,r10)
    mov.l   @(24,r8), r0
    mov.l   r0, @(8,r10)
    li      r4, fmt_clk2
    mov     #PG_CLOCK, r5
    mov     #4, r6
    li      r7, C_WHITE
    CALL    emit
    mov.l   @(32,r8), r0
    mov.l   r0, @r10
    mov.l   @(36,r8), r0
    mov.l   r0, @(4,r10)
    li      r4, fmt_clk4
    mov     #PG_CLOCK, r5
    mov     #5, r6
    li      r7, C_WHITE
    CALL    emit
    mov.l   @(40,r8), r0
    mov.l   r0, @r10
    mov.l   @(44,r8), r0
    mov.l   r0, @(4,r10)
    li      r4, fmt_clk5
    mov     #PG_CLOCK, r5
    mov     #6, r6
    li      r7, C_WHITE
    CALL    emit
    li      r4, fmt_clk3
    mov     #7, r5
    li      r6, C_WHITE
    mov.l   @(28,r8), r7
    CALL    clock_row
    li      r4, fmt_clk6
    mov     #9, r5
    li      r6, C_GREEN
    mov.l   @(4,r9), r7
    CALL    clock_row
    li      r4, fmt_clk7
    mov     #10, r5
    li      r6, C_GREEN
    mov.l   @(8,r9), r7
    CALL    clock_row
    li      r4, fmt_clk8
    mov     #11, r5
    li      r6, C_GREEN
    mov.l   @(12,r9), r7
    CALL    clock_row
    li      r4, fmt_clk9
    mov     #12, r5
    li      r6, C_GREEN
    mov.l   @(16,r9), r7
    CALL    clock_row
    li      r4, fmt_clk11
    mov     #14, r5
    li      r6, C_GREEN
    mov.l   @(36,r9), r7
    CALL    clock_row
    li      r4, fmt_clk12
    mov     #15, r5
    li      r6, C_GREEN
    mov.l   @(40,r9), r7
    CALL    clock_row
    li      r1, vid_info
    mov.l   @r1, r0
    mov.l   r0, @r10
    mov.l   @(4,r1), r0
    shll2   r0
    li      r1, mode_names
    add     r1, r0
    mov.l   r0, @(4,r10)
    mov.l   @r8, r0
    mov.l   r0, @(8,r10)
    li      r1, CCR
    mov.l   @r1, r0
    mov.l   r0, @(12,r10)
    li      r4, fmt_clk10
    mov     #PG_CLOCK, r5
    mov     #17, r6
    li      r7, C_WHITE
    CALL    emit
    li      r4, fmt_done
    mov     #PG_CLOCK, r5
    mov     #20, r6
    li      r7, C_GREY
    CALL    emit_plain
    li      r4, fmt_blank
    mov     #PG_CLOCK, r5
    mov     #21, r6
    li      r7, C_GREY
    CALL    emit_plain
    LEAVE
    .pool

! ============================================================================
! Data
! ============================================================================
    .align 4
args:       .space 32
tmpv:       .space 96
prng:       .long 0
trap_count: .long 0
cur_page:   .long 0
cur_stage:  .long 5
str_pass:   .ascii "PASS"
str_fail:   .ascii "FAIL"
str_rn:     .ascii "RN"
str_rz:     .ascii "RZ"
mode_names: .ascii "VGA NTSCPAL "
    .align 4
page_sub:
    .long sub_sum, sub_det, sub_det, sub_spec, sub_edge, sub_clock

fmt_title:  .asciz "ILLBLEED HW PROBE 3  V3.000  PAGE %1D/%1D"
fmt_foot:   .asciz "PHOTOGRAPH EVERY PAGE (CK = ROW CHECK)"
fmt_blank:  .asciz " "
sub_sum:    .asciz "ID TEST      RES  HASH      WRONG BLKS"
sub_det:    .asciz "FIRST WRONG: INPUT, HW, EXPECTED"
sub_spec:   .asciz "SPECIAL CASES (+FPSCR): WRONG WORDS"
sub_edge:   .asciz "EDGE CASES (DN=1): WRONG WORDS"
sub_clock:  .asciz "CLOCK: CPU, TMU0, VBLANK VS AICA RTC"
fmt_sum:    .asciz "%2D %9A %4A %8X %6D %4D"
fmt_sum_tot: .asciz "PASS %2D  FAIL %2D  FPU TRAPS %6D"
fmt_sum_note: .asciz "PAGES 2-5: DETAILS. PAGE 6: CLOCK"
fmt_da_ok:  .asciz "%2D %9A WORDS OK  TRAP %4D"
fmt_da_bad: .asciz "%2D %9A WORD %7D TRAP %4D"
fmt_db_w:   .asciz " IN %8X HW %8X EX %8X"
fmt_db_b:   .asciz " BLK %4D HW %8X EX %8X"
fmt_db_ok:  .asciz " ALL BLOCKS MATCH"
fmt_lst:    .asciz "W%4D HW %8X EX %8X"
fmt_lst_none: .asciz "NO WRONG WORDS"
fmt_lst_tot: .asciz "WRONG WORDS IN ALL %6D"
fmt_bas_h:  .asciz "PLAIN OPS, WRONG IN FIRST 2048 SETS"
fmt_bas1:   .asciz "%2A ADD%5D SUB%5D MUL%5D DIV%5D"
fmt_bas2:   .asciz "%2A SQR%5D FMA%5D FLT%5D TRC%5D"
fmt_progress: .asciz "MEASURING %3D OF %3D S ..."
fmt_clk_wait: .asciz "(WAIT FOR THE RESULTS, ABOUT 25 S)"
fmt_done:   .asciz "CLOCK TEST DONE"
fmt_clk1:   .asciz "RTC START %4X%4X  SECONDS %3D"
fmt_clk2:   .asciz "EDGES %3D  JUMPS %3D  GLITCH %3D"
fmt_clk3:   .asciz "TMU TICKS TOTAL %10D"
fmt_clk4:   .asciz "TK/S MIN %8D MAX %8D"
fmt_clk5:   .asciz "VBLANKS %5D  SPAN %10D"
fmt_clk6:   .asciz "TMU TICKS PER RTC S %10.1D"
fmt_clk7:   .asciz "TMU ERROR VS RTC %8.1S PPM"
fmt_clk8:   .asciz "VBLANK HZ BY RTC   %8.4D"
fmt_clk9:   .asciz "VBLANK HZ BY TMU   %8.4D"
fmt_clk10:  .asciz "CABLE %1D %4A STATUS %1D CCR %4X"
fmt_clk11:  .asciz "CPU CYCLES PER RTC S %10D"
fmt_clk12:  .asciz "CPU CYCLES PER TMU TICK %8.4D"

    .align 4
    .include "probe3_data.s"

    .assert end_of_program <= DIAG_SAVE - 0xA0000000 + 0x80000000, "program overlaps DIAG_SAVE"
end_of_program:
