! ============================================================================
! Dreamcast hardware probe disc 4 (1ST_READ.BIN, entered at 0x8C010000)
!
! Original work, MIT licence (part of illbleed-recomp).  Build with
! build4.py, which runs probe4_gen.py (kernels, DSP command lists, the ARM7
! program) and harness/dsp_expect.c (our AICA model's DSP values).
!
! Questions (see results/probe4_expected.txt for what each answer means):
!   1. CLOCK  5 AICA RTC seconds: CPU cycles (performance counter), TMU0,
!             vblank (a repeat of disc 3's clock page).
!   2. DSP    disc 2's two DSP programs again, loaded safely (MADRS[0] on a
!             scratch word, MPRO written word 3, 1, 0, 2, results read while
!             the program runs, stopped by clearing word 2 first), plus
!             direct MEMS reads.
!   3. SH-4   per-access memory / MMIO / cache costs and instruction timing:
!             N iterations of U operations, 5 runs, minimum and median, from
!             the performance counter (CPU cycles) or, where it does not
!             run, TMU0 x 16.
!   4. ARM7   small ARM programs in sound RAM time themselves with a
!             channel's sample counter (CA via the monitor register): cycles
!             per iteration at 22.5792 MHz, slowdown while the SH-4 uses the
!             G2 bus or 64 channels play, FIQ rate and cost, reset state.
!   5. DMA/TA (last, after one pass over all pages, as it is the most likely
!             to hang): G2 DMA, CH2 DMA to texture memory, TA FIFO input by
!             store queue, plain stores and CH2 DMA, G2 writes with no FIFO
!             wait.
!
! Entry: as probe3.s (SR.BL = 1, dead VBR, caches off; see dclib/hw.s).  An
! FPU exception trap is counted and skipped, trapa #n and the TMU1 interrupt
! are counted and return; anything else shows the exception screen.
! ============================================================================

    .equ STACK_TOP,   0x8C0F0000
    .equ INFO,        0x8C0BFF00   ! +0 magic, +28 pages drawn, +32 version,
                                   ! +36 stage, +44 pages, +48 TEXT, +52 RES
    .equ TEXT,        0x8C0C0000
    .equ RES,         0x8C0D0000
    .equ RES_CLK,     RES
    .equ RES_DSP,     RES + 0x200  ! one word per DSP row, then stray count, first
    .equ RES_K,       RES + 0x400  ! per kernel 32 bytes: min, med cycles, min, med
                                   ! TMU ticks, extra (of the minimum run)
    .equ RES_KP,      RES + 0x1200 ! per kernel page: PMC sum (lo, hi), TMU sum (lo, hi)
    .equ RES_ARM,     RES + 0x1400 ! per ARM test 32 bytes (see arm_test)
    .equ RES_BOOT,    RES + 0x1700 ! ARM at its first reset: CPSR, R13, R14, boots; boots at the end
    .equ RES_DMA,     RES + 0x1800 ! per DMA/TA test 16 bytes: cycles, status, extra, attempt
    .equ MAGIC_RUN,   0x204E5552
    .equ MAGIC_DONE,  0x454E4F44
    .equ VERSION,     0x0400

    .equ CLOCK_SECS,  5
    .equ HOLD_FIELDS, 360          ! each new page: 6 s
    .equ SAFE_FIELDS, 300          ! the pass over all pages before the risky stage: 5 s each
    .equ PAGE_FIELDS, 480          ! the final loop: 8 s each
    .equ CRASH_AT,    0
    .equ SAFE,        0
    .equ RISKY,       1            ! -D RISKY=0: no DMA / TA / unguarded G2 stage
    .equ NRUNS,       5

    .equ TEXT_X0,     80
    .equ TEXT_Y0,     32
    .equ ROWB,        44
    .equ NPAGES,      13
    .equ PG_CLOCK,    0
    .equ PG_DSP1,     1
    .equ PG_DSP2,     2
    .equ PG_DSP3,     3
    .equ PG_ARM1,     10
    .equ PG_ARM2,     11
    .equ PG_DMA,      12

    .equ CCR_A,       0x0909
    .equ RTC_HI,      0xA0710000
    .equ RTC_LO,      0xA0710004
    .equ TICKS_S,     12500000
    .equ TICKS_MS,    12500
    .equ PMCR1,       0xFF000084
    .equ PMCTR1H,     0xFF100004
    .equ PMCTR1L,     0xFF100008
    .equ FPSCR_STD,   0x00040000
    .equ AICA_REG,    0xA0700000
    .equ ARAM,        0xA0800000
    .equ G2_FIFO,     0xA05F688C
    .equ MARK32,      0x5A5A5A5A
    .equ IPRA,        0xFFD00004
    .equ TRA,         0xFF000020
    .equ DMA_SRC,     0x8C300000   ! 256 KB DMA source (filled through P2)
    .equ TA_BUF,      0x8C380000   ! TA list for the CH2 DMA test

    .equ C_RED,       0xF800
    .equ C_ORANGE,    0xFC00

    .include "dclib/hw.s"
    .include "dclib/macros.s"

    .org 0x8C010000
start:
    DIAG_ENTRY
    li      r15, STACK_TOP
    CALL    diag_install        ! stage 1: diag VBR, SR.BL = 0
    li      r0, p4_vec - 0x100  ! own VBR (FPU trap, trapa, TMU1)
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
    CALL    pmc_check
    mov     #4, r4
    CALL    diag_stage
    CRASHPOINT 4
    CALL    text_init

    ! ---- 1. clock ----
    mov     #1, r4
    mov     #0, r5
    CALL    diag_where
    mov     #5, r4
    CALL    stage_bar
    CALL    clock_page_head
    mov     #PG_CLOCK, r4
    CALL    show_page
    CALL    clock_test
    CALL    clock_page
    mov     #PG_CLOCK, r4
    CALL    reveal

    ! ---- 2. AICA DSP ----
    mov     #6, r4
    CALL    stage_bar
    mov     #2, r4
    mov     #0, r5
    CALL    diag_where
    li      r4, aica_init_list
    CALL    run_list
    mov     #2, r4
    mov     #1, r5
    CALL    diag_where
    CALL    dsp_test
    CALL    dsp_pages
    mov     #PG_DSP1, r4
    CALL    reveal
    mov     #PG_DSP2, r4
    CALL    reveal
    mov     #PG_DSP3, r4
    CALL    reveal

    ! ---- 3. SH-4 timing, kernel pages 0-5 ----
    mov     #7, r4
    CALL    stage_bar
    mov     #0, r8
m_kp:
    mov     r8, r4
    CALL    run_kpage
    mov     r8, r4
    CALL    kp_rows
    mov     r8, r4
    CALL    kp_screen_of
    mov     r0, r4
    CALL    reveal
    add     #1, r8
    mov     r8, r0
    cmp/eq  #6, r0
    bf      m_kp

    ! ---- 4. ARM7 ----
    mov     #6, r4
    CALL    stage_bar
    CALL    arm_section
    CALL    arm_pages
    mov     #PG_ARM1, r4
    CALL    reveal
    mov     #PG_ARM2, r4
    CALL    reveal

    ! ---- 5. one pass over every page, then the risky stage ----
    li      r0, RISKY
    tst     r0, r0
    bt      m_done
    mov     #0, r8
m_safe:
    mov     r8, r4
    CALL    show_page
    li      r9, SAFE_FIELDS
m_sw:
    CALL    wait_vbl
    bt      m_sn
    dt      r9
    bf      m_sw
m_sn:
    add     #1, r8
    mov     r8, r0
    cmp/eq  #PG_DMA, r0
    bf      m_safe
    mov     #7, r4
    CALL    stage_bar
    CALL    dma_head
    mov     #PG_DMA, r4
    CALL    show_page
    mov     #6, r4
    CALL    run_kpage
    mov     #6, r4
    CALL    kp_rows
    mov     #PG_DMA, r4
    CALL    show_page
    CALL    dma_section
    mov     #PG_DMA, r4
    CALL    reveal

m_done:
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
! Vectors (VBR + 0x100 / 0x400 / 0x600), entered with RB = 1
!   EXPEVT 0x160 trapa #0x30: counted, return (SPC is already the next
!                instruction); other trapa numbers (CRASHPOINT, bad list
!                entry) go to the exception screen
!   EXPEVT 0x120 FPU trap: counted, skipped
!   INTEVT 0x420 TMU1 underflow: UNF cleared, counted, return
!   anything else: the diag exception screen
! The trapa #0x30 path is 16 instructions and the TMU1 path 14, each\n! including rte and its delay slot.
! ============================================================================
    .align 4
p4_vec:
    li      r1, EXPEVT
    mov.l   @r1, r0
    li      r2, 0x160
    cmp/eq  r2, r0
    bt      p4_trapa
    li      r2, 0x120
    cmp/eq  r2, r0
    bf      p4_other
    li      r1, fpu_traps
    mov.l   @r1, r0
    add     #1, r0
    mov.l   r0, @r1
    stc     spc, r0
    add     #2, r0
    ldc     r0, spc
    rte
    nop
p4_trapa:
    li      r1, TRA
    mov.l   @r1, r0
    li      r2, 0x30 << 2       ! only trapa #0x30 (the TRAPA kernel) returns
    cmp/eq  r2, r0
    bf      p4_other
    li      r1, trap_count
    mov.l   @r1, r0
    add     #1, r0
    mov.l   r0, @r1
    rte
    nop
p4_other:
    li      r1, diag_exc
    jmp     @r1
    mov     #1, r0
    .pool
p4_vpad:
    .space  p4_vec + 0x300 - p4_vpad
p4_v400:
    li      r1, diag_exc
    jmp     @r1
    mov     #4, r0
    .pool
p4_v4pad:
    .space  p4_v400 + 0x200 - p4_v4pad
p4_v600:
    li      r1, INTEVT
    mov.l   @r1, r0
    li      r2, 0x420
    cmp/eq  r2, r0
    bf      p4_iother
    li      r1, 0xFFD8001C      ! TCR1: clear UNF, keep UNIE
    mov     #0x20, r0
    mov.w   r0, @r1
    li      r1, irq_count
    mov.l   @r1, r0
    add     #1, r0
    mov.l   r0, @r1
    rte
    nop
p4_iother:
    li      r1, diag_exc
    jmp     @r1
    mov     #6, r0
    .pool
    .assert p4_v400 - p4_vec == 0x300
    .assert p4_v600 - p4_vec == 0x500

! irq_on / irq_off: TMU1 underflow interrupt every 125 TMU ticks, priority
! 15, SR.IMASK 14 (so nothing else can interrupt).  Called from the IRQTMU1
! kernel (r0-r2 only).
irq_on:
    li      r1, irq_count
    mov     #0, r0
    mov.l   r0, @r1
    li      r1, TMU_BASE
    mov     #1, r0
    mov.b   r0, @(4,r1)         ! TSTR: TMU0 only
    mov     #124, r0
    mov.l   r0, @(20,r1)        ! TCOR1
    mov.l   r0, @(24,r1)        ! TCNT1
    mov     #0x20, r0
    mov.w   r0, @(28,r1)        ! TCR1: UNIE, Pphi/4
    li      r2, IPRA
    li      r0, 0x0F00          ! TMU1 priority 15
    mov.w   r0, @r2
    mov     #3, r0
    mov.b   r0, @(4,r1)         ! TSTR: TMU0 + TMU1
    li      r0, 0x400000E0
    ldc     r0, sr
    rts
    nop
    .pool
irq_off:
    li      r0, 0x400000F0
    ldc     r0, sr
    li      r1, TMU_BASE
    mov     #1, r0
    mov.b   r0, @(4,r1)
    mov     #0, r0
    mov.w   r0, @(28,r1)
    li      r2, IPRA
    mov.w   r0, @r2
    li      r1, irq_count
    mov.l   @r1, r0
    li      r1, kextra
    mov.l   r0, @r1
    rts
    nop
    .pool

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

! pmc_check: pmc_ok = 1 if the counter moves (it reads 0 in our runtime and
! in Flycast; then every cycle count comes from TMU0 x 16)
pmc_check:
    li      r1, PMCTR1L
    mov.l   @r1, r2
    mov     #100, r3
pc_l:
    dt      r3
    bf      pc_l
    mov.l   @r1, r0
    sub     r2, r0
    tst     r0, r0
    movt    r0
    xor     #1, r0
    li      r1, pmc_ok
    rts
    mov.l   r0, @r1
    .pool

! cyc_now -> r0: CPU cycles (PMC low word, or -TCNT0 x 16).  r0-r2.
cyc_now:
    li      r1, pmc_ok
    mov.l   @r1, r0
    tst     r0, r0
    bt      cn_tmu
    li      r1, PMCTR1L
    rts
    mov.l   @r1, r0
cn_tmu:
    li      r1, TCNT0
    mov.l   @r1, r0
    neg     r0, r0
    shll2   r0
    rts
    shll2   r0
    .pool

! wait_ticks(r4 = TMU0 ticks)
wait_ticks:
    li      r2, TCNT0
    mov.l   @r2, r3
wt_loop:
    mov.l   @r2, r0
    mov     r3, r1
    sub     r0, r1
    cmp/hs  r4, r1
    bf      wt_loop
    rts
    nop
    .pool

! wait_ms(r4 = milliseconds)
wait_ms:
    li      r1, TICKS_MS
    mul.l   r1, r4
    li      r0, wait_ticks
    jmp     @r0
    sts     macl, r4
    .pool

! ratio(r4 = v, r5 = m, r6 = d) -> r0 = v * m / d (0xFFFFFFFF if it does
! not fit or d = 0; shown as ####)
ratio:
    sts.l   pr, @-r15
    dmulu.l r4, r5
    sts     mach, r4
    sts     macl, r5
    tst     r6, r6
    bt      ra_ovf
    cmp/hs  r6, r4
    bt      ra_ovf
    CALL    udiv64
    lds.l   @r15+, pr
    rts
    nop
ra_ovf:
    mov     #-1, r0
    lds.l   @r15+, pr
    rts
    nop
    .pool

! sratio(r4 = signed v, r5 = m, r6 = d) -> r0 = v * m / d, signed
sratio:
    sts.l   pr, @-r15
    mov.l   r8, @-r15
    mov     #0, r8
    cmp/pz  r4
    bt      sr_p
    neg     r4, r4
    mov     #1, r8
sr_p:
    CALL    ratio
    tst     r8, r8
    bt      sr_o
    neg     r0, r0
sr_o:
    mov.l   @r15+, r8
    lds.l   @r15+, pr
    rts
    nop
    .pool

! add64(r4 = {lo, hi}, r5 = value)
add64:
    mov.l   @r4, r0
    clrt
    addc    r5, r0
    mov.l   r0, @r4
    mov.l   @(4,r4), r0
    mov     #0, r1
    addc    r1, r0
    rts
    mov.l   r0, @(4,r4)

sort_u32:
    mov     #1, r6
so_outer:
    cmp/hs  r5, r6
    bt      so_done
    mov     r6, r0
    shll2   r0
    mov.l   @(r0,r4), r1
    mov     r6, r2
so_inner:
    tst     r2, r2
    bt      so_place
    mov     r2, r0
    add     #-1, r0
    shll2   r0
    mov.l   @(r0,r4), r3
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

! ============================================================================
! Pages (as probe3.s)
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
    li      r1, page_hdr        ! column header (row 2), if the page has one
    mov     r8, r0
    shll2   r0
    mov.l   @(r0,r1), r4
    tst     r4, r4
    bt      ti_nohdr
    li      r5, args
    CALL    rowf
    mov     r8, r4
    mov     #2, r5
    li      r6, C_CYAN
    mov     #0, r7
    CALL    put_row
ti_nohdr:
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
    li      r1, pmc_ok
    mov.l   @r1, r0
    mov.l   r0, @r10
    li      r4, fmt_clk13
    mov     #PG_CLOCK, r5
    mov     #18, r6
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
! AICA access (SH-4 side, through the G2 bus), as probe2.s
! ============================================================================
! g2_wait: until the G2 FIFO is empty (bounded)
g2_wait:
    li      r1, G2_FIFO
    li      r2, 0x1800
g2w_loop:
    mov.l   @r1, r0
    tst     #0x11, r0
    bt      g2w_out
    dt      r2
    bf      g2w_loop
g2w_out:
    rts
    nop
    .pool

! aica_w(r4 = register offset, r5 = value)
aica_w:
    sts.l   pr, @-r15
    CALL    g2_wait
    li      r1, AICA_REG
    add     r4, r1
    mov.l   r5, @r1
    lds.l   @r15+, pr
    rts
    nop
    .pool

! aica_r(r4 = register offset) -> r0 (16 bits)
aica_r:
    sts.l   pr, @-r15
    CALL    g2_wait
    li      r1, AICA_REG
    add     r4, r1
    mov.l   @r1, r0
    extu.w  r0, r0
    lds.l   @r15+, pr
    rts
    nop
    .pool

! aram_w(r4 = sound RAM offset, r5 = 32-bit value)
aram_w:
    sts.l   pr, @-r15
    CALL    g2_wait
    li      r1, ARAM
    add     r4, r1
    mov.l   r5, @r1
    lds.l   @r15+, pr
    rts
    nop
    .pool

! aram_r(r4 = sound RAM offset) -> r0
aram_r:
    sts.l   pr, @-r15
    CALL    g2_wait
    li      r1, ARAM
    add     r4, r1
    mov.l   @r1, r0
    lds.l   @r15+, pr
    rts
    nop
    .pool

! run_list(r4 = command list from probe4_gen.py): (op << 24 | address, value)
!   0 register write, 1 sound RAM write, 2/3 fill with zero/marker, 4 wait ms,
!   5 scan for words other than the marker (dsp_stray: count, first),
!   6-9 read a result of kind op - 6 (read_res) and store it at rd_ptr++,
!   0x7F end
run_list:
    ENTER
    mov     r4, r8
rl_loop:
    mov.l   @r8+, r9
    mov.l   @r8+, r10
    mov     r9, r0
    shlr16  r0
    shlr8   r0
    li      r1, 0x00FFFFFF
    and     r1, r9
    tst     r0, r0
    bt      rl_w
    cmp/eq  #1, r0
    bt      rl_m
    cmp/eq  #2, r0
    bt      rl_z
    cmp/eq  #3, r0
    bt      rl_k
    cmp/eq  #4, r0
    bt      rl_t
    cmp/eq  #5, r0
    bt      rl_s
    cmp/eq  #0x7F, r0
    bt      rl_out
    add     #-6, r0
    mov     #4, r1
    cmp/hs  r1, r0
    bt      rl_bad
    mov     r0, r4
    mov     r9, r5
    CALL    read_res
    li      r1, rd_ptr
    mov.l   @r1, r2
    mov.l   r0, @r2
    add     #4, r2
    bra     rl_loop
    mov.l   r2, @r1
rl_bad:
    trapa   #0x21               ! bad list entry
rl_w:
    mov     r9, r4
    mov     r10, r5
    CALL    aica_w
    bra     rl_loop
    nop
rl_m:
    mov     r9, r4
    mov     r10, r5
    CALL    aram_w
    bra     rl_loop
    nop
rl_z:
    bra     rl_fill
    mov     #0, r11
rl_k:
    li      r11, MARK32
rl_fill:
    tst     r10, r10
    bt      rl_loop
rl_f1:
    mov     r9, r4
    mov     r11, r5
    CALL    aram_w
    add     #4, r9
    dt      r10
    bf      rl_f1
    bra     rl_loop
    nop
rl_t:
    mov     r9, r4              ! milliseconds (address field)
    CALL    wait_ms
    bra     rl_loop
    nop
rl_s:
    tst     r10, r10
    bt      rl_loop
rl_s1:
    mov     r9, r4
    CALL    aram_r
    li      r1, MARK32
    cmp/eq  r1, r0
    bt      rl_s2
    li      r1, dsp_stray
    mov.l   @r1, r0
    tst     r0, r0
    bf      rl_s3
    mov.l   r9, @(4,r1)         ! first
rl_s3:
    add     #1, r0
    mov.l   r0, @r1
rl_s2:
    add     #4, r9
    dt      r10
    bf      rl_s1
    bra     rl_loop
    nop
rl_out:
    LEAVE
    .pool

! read_res(r4 = kind, r5 = address) -> r0
!   0 sound RAM 16-bit word   1 AICA register (16 bits)
!   2 MIXS: (reg + 4) << 4 | (reg & 15)   3 MEMS: (reg + 4) << 8 | (reg & 0xFF)
read_res:
    ENTER
    mov     r4, r8
    mov     r5, r9
    tst     r8, r8
    bf      rr_reg
    mov     r9, r4
    mov     #-4, r1
    and     r1, r4
    CALL    aram_r
    mov     r0, r2
    mov     r9, r0
    tst     #2, r0
    bt      rr_lo
    shlr16  r2
rr_lo:
    bra     rr_out
    extu.w  r2, r0
rr_reg:
    mov     r8, r0
    cmp/eq  #1, r0
    bf      rr_mx
    mov     r9, r4
    CALL    aica_r
    bra     rr_out
    nop
rr_mx:
    mov     r8, r0
    cmp/eq  #2, r0
    bf      rr_mems
    mov     r9, r4
    add     #4, r4
    CALL    aica_r
    shll2   r0
    shll2   r0
    mov     r0, r10
    mov     r9, r4
    CALL    aica_r
    and     #15, r0
    bra     rr_out
    or      r10, r0
rr_mems:
    mov     r9, r4
    add     #4, r4
    CALL    aica_r
    shll8   r0
    mov     r0, r10
    mov     r9, r4
    CALL    aica_r
    and     #0xFF, r0
    or      r10, r0
rr_out:
    LEAVE
    .pool

! ============================================================================
! 2. AICA DSP: one command list loads, runs, reads (while running) and stops
!    both programs; the stray-write scan runs while P1 runs
! ============================================================================
dsp_test:
    ENTER
    li      r1, dsp_stray
    mov     #0, r0
    mov.l   r0, @r1
    mov.l   r0, @(4,r1)
    li      r1, rd_ptr
    li      r0, RES_DSP
    mov.l   r0, @r1
    li      r4, dsp_list
    CALL    run_list
    li      r1, dsp_stray
    li      r2, RES_DSP + DSP_NROWS * 4
    mov.l   @r1, r0
    mov.l   r0, @r2
    mov.l   @(4,r1), r0
    mov.l   r0, @(4,r2)
    LEAVE
    .pool

dsp_pages:
    ENTER
    mov     #0, r10             ! row index
    mov     #PG_DSP1, r11
    mov     #3, r12
dp_loop:
    li      r1, args
    mov.l   r10, @r1
    mov     r10, r0
    shll2   r0
    shll2   r0
    li      r2, dsp_rows + 4
    add     r2, r0
    mov.l   r0, @(4,r1)         ! name
    mov     r10, r0
    shll2   r0
    li      r2, RES_DSP
    mov.l   @(r0,r2), r3
    mov.l   r3, @(8,r1)
    li      r2, dsp_expect
    mov.l   @(r0,r2), r2
    mov.l   r2, @(12,r1)
    mov     #61, r0             ! '='
    cmp/eq  r2, r3
    bt      dp_m
    mov     #88, r0             ! 'X'
dp_m:
    mov.l   r0, @(16,r1)
    li      r4, fmt_dsp
    mov     r11, r5
    mov     r12, r6
    li      r7, C_WHITE
    CALL    emit
    add     #1, r12
    mov     r12, r0
    cmp/eq  #23, r0
    bf      dp_n
    mov     #3, r12
    add     #1, r11
dp_n:
    add     #1, r10
    mov     r10, r0
    cmp/eq  #DSP_NROWS, r0
    bf      dp_loop
    li      r1, args
    li      r2, RES_DSP + DSP_NROWS * 4
    mov.l   @r2, r0
    mov.l   r0, @r1
    mov.l   @(4,r2), r0
    mov.l   r0, @(4,r1)
    li      r0, DSP_STRAY_EXP
    mov.l   r0, @(8,r1)
    li      r4, fmt_stray
    mov     r11, r5
    mov     r12, r6
    add     #1, r6
    li      r7, C_WHITE
    CALL    emit
    LEAVE
    .pool

! ============================================================================
! 3. SH-4 timing kernels (gen/probe4_kernels.s): kdesc = (kernel, N, U, CCR)
! ============================================================================
! kcall(r4 = N, r5 = kernel): kt = TCNT0, PMC before; TCNT0, PMC after.
! The kernel may clobber r0-r14 and FPSCR (restored here).
kcall:
    ENTER
    li      r1, kt
    li      r2, TCNT0
    li      r3, PMCTR1L
    mov.l   @r2, r0
    mov.l   r0, @r1
    mov.l   @r3, r0
    jsr     @r5
    mov.l   r0, @(4,r1)
    li      r3, PMCTR1L
    mov.l   @r3, r0
    li      r2, TCNT0
    mov.l   @r2, r6
    li      r1, kt
    mov.l   r0, @(12,r1)
    mov.l   r6, @(8,r1)
    li      r0, FPSCR_STD
    lds     r0, fpscr
    LEAVE
    .pool

! run_kernel(r4 = index): NRUNS runs; RES_K + 32 * index: +0 min cycles,
! +4 median cycles, +8 min TMU ticks, +12 median ticks, +16 kextra (IRQs),
! +20 trapa count
run_kernel:
    ENTER
    mov     r4, r8
    mov     r4, r0
    shll2   r0
    shll2   r0
    li      r1, kdesc
    add     r1, r0
    mov     r0, r9
    mov.l   @(12,r9), r4
    li      r1, CCR_A
    cmp/eq  r1, r4
    bt      rk_c0
    CALL    ccr_set + P2OFS
rk_c0:
    li      r1, kextra
    mov     #0, r0
    mov.l   r0, @r1
    li      r1, trap_count
    mov.l   @r1, r13
    mov     #0, r10
rk_run:
    mov.l   @(4,r9), r4
    mov.l   @r9, r5
    CALL    kcall
    li      r1, kt
    mov.l   @r1, r11
    mov.l   @(8,r1), r0
    sub     r0, r11             ! ticks = t0 - t1 (TCNT0 counts down)
    mov.l   @(12,r1), r12
    mov.l   @(4,r1), r0
    sub     r0, r12             ! PMC cycles
    li      r4, kp_sum
    mov     r12, r5
    CALL    add64
    li      r4, kp_sum + 8
    mov     r11, r5
    CALL    add64
    li      r1, pmc_ok
    mov.l   @r1, r0
    tst     r0, r0
    bf      rk_p
    mov     r11, r12
    shll2   r12
    shll2   r12                 ! no counter: cycles = ticks x 16
rk_p:
    mov     r10, r0
    shll2   r0
    li      r1, kcyc
    mov.l   r12, @(r0,r1)
    li      r1, ktick
    mov.l   r11, @(r0,r1)
    add     #1, r10
    mov     r10, r0
    cmp/eq  #NRUNS, r0
    bf      rk_run
    li      r4, kcyc
    mov     #NRUNS, r5
    CALL    sort_u32
    li      r4, ktick
    mov     #NRUNS, r5
    CALL    sort_u32
    mov     r8, r0
    shll2   r0
    shll2   r0
    shll    r0
    li      r1, RES_K
    add     r0, r1
    li      r2, kcyc
    mov.l   @r2, r0
    mov.l   r0, @r1
    mov.l   @(8,r2), r0
    mov.l   r0, @(4,r1)
    li      r2, ktick
    mov.l   @r2, r0
    mov.l   r0, @(8,r1)
    mov.l   @(8,r2), r0
    mov.l   r0, @(12,r1)
    li      r2, kextra
    mov.l   @r2, r0
    mov.l   r0, @(16,r1)
    li      r2, trap_count
    mov.l   @r2, r0
    sub     r13, r0
    mov.l   r0, @(20,r1)
    mov.l   @(12,r9), r4
    li      r1, CCR_A
    cmp/eq  r1, r4
    bt      rk_out
    mov     r1, r4
    CALL    ccr_set + P2OFS
rk_out:
    LEAVE
    .pool

! kp_range(r4 = kernel page) -> r0 = first kernel, r1 = count
kp_range:
    li      r2, kpages
    shll2   r4
    shll    r4
    add     r4, r2
    mov.l   @r2, r0
    rts
    mov.l   @(4,r2), r1
    .pool

! kp_screen_of(r4 = kernel page) -> r0 = screen page
kp_screen_of:
    mov     #6, r0
    cmp/hs  r0, r4
    bt      kso_dma
    mov     r4, r0
    rts
    add     #4, r0
kso_dma:
    rts
    mov     #PG_DMA, r0

! run_kpage(r4 = kernel page): every kernel of the page; page sums of PMC
! cycles and TMU ticks at RES_KP + 16 * page
run_kpage:
    ENTER
    mov     r4, r8
    li      r1, kp_sum
    mov     #0, r0
    mov.l   r0, @r1
    mov.l   r0, @(4,r1)
    mov.l   r0, @(8,r1)
    mov.l   r0, @(12,r1)
    mov     r8, r4
    CALL    kp_range
    mov     r0, r9
    mov     r1, r10
rp_l:
    mov     #3, r4
    mov     r9, r5
    CALL    diag_where
    mov     r9, r4
    CALL    run_kernel
    add     #1, r9
    dt      r10
    bf      rp_l
    mov     r8, r0
    shll2   r0
    shll2   r0
    li      r1, RES_KP
    add     r0, r1
    li      r2, kp_sum
    mov.l   @r2, r0
    mov.l   r0, @r1
    mov.l   @(4,r2), r0
    mov.l   r0, @(4,r1)
    mov.l   @(8,r2), r0
    mov.l   r0, @(8,r1)
    mov.l   @(12,r2), r0
    mov.l   r0, @(12,r1)
    LEAVE
    .pool

! ratio64(r4 = &{lo, hi} numerator, r5 = &{lo, hi} denominator, r6 = m)
!   -> r0 = num * m / den (both shifted down until they fit in 32 bits)
ratio64:
    sts.l   pr, @-r15
    mov.l   @r4, r0
    mov.l   @(4,r4), r1
    mov.l   @r5, r2
    mov.l   @(4,r5), r3
r64_l:
    mov     r1, r7
    or      r3, r7
    tst     r7, r7
    bt      r64_go
    shlr    r1
    rotcr   r0
    shlr    r3
    bra     r64_l
    rotcr   r2
r64_go:
    mov     r0, r4
    mov     r6, r5
    mov     r2, r6
    CALL    ratio
    lds.l   @r15+, pr
    rts
    nop
    .pool

! kres(r4 = kernel index) -> r0 = RES_K entry, r1 = kdesc entry
kres:
    mov     r4, r0
    shll2   r0
    shll2   r0
    li      r1, kdesc
    add     r0, r1
    shll    r0
    li      r2, RES_K
    rts
    add     r2, r0
    .pool

! kp_rows(r4 = kernel page): one row per kernel from row 3, the counter check
! on row 23, the IRQ / trapa row on the FPU2 page
kp_rows:
    ENTER
    mov     r4, r8
    CALL    kp_screen_of
    mov     r0, r11
    mov     r8, r4
    CALL    kp_range
    mov     r0, r9
    mov     r1, r10
    mov     #3, r12
kr_l:
    mov     r9, r4
    CALL    kres
    mov     r0, r14             ! results
    mov     r1, r13             ! descriptor
    li      r1, args
    mov     r9, r0
    shll2   r0
    shll    r0
    li      r2, kname
    add     r2, r0
    mov.l   r0, @r1
    mov.l   @r14, r4
    mov     #100, r5
    mov.l   @(4,r13), r6
    CALL    ratio
    li      r1, args
    mov.l   r0, @(4,r1)
    mov.l   @(8,r13), r0
    mov.l   r0, @(8,r1)
    mov.l   @(4,r13), r6
    mov.l   @(8,r13), r0
    mul.l   r0, r6
    sts     macl, r6
    mov.l   @r14, r4
    mov     #100, r5
    CALL    ratio
    li      r1, args
    mov.l   r0, @(12,r1)
    mov.l   @(4,r13), r6
    mov.l   @(8,r13), r0
    mul.l   r0, r6
    sts     macl, r6
    mov.l   @(4,r14), r4
    mov     #100, r5
    CALL    ratio
    li      r1, args
    mov.l   r0, @(16,r1)
    li      r4, fmt_k
    mov     r11, r5
    mov     r12, r6
    li      r7, C_WHITE
    CALL    emit
    add     #1, r12
    add     #1, r9
    dt      r10
    bf      kr_l
    ! counter check: PMC cycles per TMU tick over the whole page
    li      r4, kp_sum
    li      r5, kp_sum + 8
    li      r6, 10000
    CALL    ratio64
    li      r1, args
    mov.l   r0, @(4,r1)
    li      r2, pmc_ok
    mov.l   @r2, r0
    mov.l   r0, @r1
    li      r4, fmt_kchk
    mov     r11, r5
    mov     #23, r6
    li      r7, C_GREEN
    CALL    emit
    mov     r8, r0
    cmp/eq  #5, r0
    bf      kr_out
    ! IRQ cost: (min cycles with TMU1 interrupts - without) / interrupts
    mov     #KI_IRQTMU1, r4
    CALL    kres
    mov     r0, r13
    mov     #KI_IRQBASE, r4
    CALL    kres
    mov     r0, r14
    li      r1, args
    mov.l   @(16,r13), r6
    mov.l   r6, @r1
    mov     #0, r0
    tst     r6, r6
    bt      kr_noirq
    mov.l   @r13, r4
    mov.l   @r14, r0
    sub     r0, r4
    mov     #100, r5
    CALL    sratio
kr_noirq:
    li      r1, args
    mov.l   r0, @(4,r1)
    mov     #KI_TRAPA, r4
    CALL    kres
    mov.l   @(20,r0), r0
    li      r1, args
    mov.l   r0, @(8,r1)
    li      r4, fmt_irq
    mov     r11, r5
    mov     #21, r6
    li      r7, C_GREEN
    CALL    emit
kr_out:
    LEAVE
    .pool

! ============================================================================
! 4. ARM7: programs in sound RAM, timed by channel 0's sample position
! ============================================================================
    .equ ARM_PAR,  0x100
    .equ P_CMD,    0x00
    .equ P_N,      0x04
    .equ P_FIQ,    0x08
    .equ P_TIMA,   0x0C
    .equ P_DONE,   0x20
    .equ P_CA0,    0x24
    .equ P_CA1,    0x28
    .equ P_FIQN,   0x2C
    .equ P_CPSR,   0x30
    .equ P_BOOTS,  0x3C
    .equ AT_SZ,    40              ! arm_tests entry: ki, N, ins, mode, mask, tima, page, 0, name
    .equ ARM_SCR,  0x180000        ! sound RAM scratch for the SH-4 load modes

! arm_reset(r4 = 1 hold, 0 run): ARMRST, bit 0 of 0x2C00
arm_reset:
    ENTER
    mov     r4, r8
    li      r4, 0x2C00
    CALL    aica_r
    mov     #-2, r1
    and     r1, r0
    or      r8, r0
    mov     r0, r5
    li      r4, 0x2C00
    CALL    aica_w
    CALL    g2_wait
    LEAVE
    .pool

arm_section:
    ENTER
    mov     #4, r4
    mov     #0, r5
    CALL    diag_where
    mov     #1, r4
    CALL    arm_reset
    li      r9, ARM_PAR
    mov     #16, r10
as_z:
    mov     r9, r4
    mov     #0, r5
    CALL    aram_w
    add     #4, r9
    dt      r10
    bf      as_z
    li      r8, arm_blob
    mov     #0, r9
    li      r10, (arm_blob_end - arm_blob) / 4
as_cp:
    mov     r9, r4
    mov.l   @r8+, r5
    CALL    aram_w
    add     #4, r9
    dt      r10
    bf      as_cp
    li      r4, arm_ch_list
    CALL    run_list
    mov     #20, r4
    CALL    wait_ms
    mov     #0, r8
as_t:
    mov     #4, r4
    mov     r8, r5
    CALL    diag_where
    mov     r8, r4
    CALL    arm_test
    tst     r8, r8
    bf      as_nb
    li      r9, RES_BOOT        ! the state the ARM7 came out of reset in
    li      r4, ARM_PAR + P_CPSR
    CALL    aram_r
    mov.l   r0, @r9
    li      r4, ARM_PAR + P_CPSR + 4
    CALL    aram_r
    mov.l   r0, @(4,r9)
    li      r4, ARM_PAR + P_CPSR + 8
    CALL    aram_r
    mov.l   r0, @(8,r9)
    li      r4, ARM_PAR + P_BOOTS
    CALL    aram_r
    mov.l   r0, @(12,r9)
as_nb:
    add     #1, r8
    mov     r8, r0
    cmp/eq  #ARM_NTESTS, r0
    bf      as_t
    li      r4, ARM_PAR + P_BOOTS
    CALL    aram_r
    li      r1, RES_BOOT
    mov.l   r0, @(16,r1)
    li      r4, arm_ch_off
    CALL    run_list
    LEAVE
    .pool

! arm_test(r4 = test): RES_ARM + 32 * test: +0 samples (0 on timeout),
! +4 SH-4 TMU ticks from release to done, +8 FIQs, +12 status (0 done,
! 1 timeout), +16 the done word
arm_test:
    ENTER
    mov     r4, r8
    mov     #AT_SZ, r0
    mul.l   r0, r4
    sts     macl, r9
    li      r1, arm_tests
    add     r1, r9
    mov     #1, r4
    CALL    arm_reset
    li      r4, ARM_PAR + P_CMD
    mov.l   @r9, r5
    CALL    aram_w
    li      r4, ARM_PAR + P_N
    mov.l   @(4,r9), r5
    CALL    aram_w
    li      r4, ARM_PAR + P_FIQ
    mov.l   @(16,r9), r5
    CALL    aram_w
    li      r4, ARM_PAR + P_TIMA
    mov.l   @(20,r9), r5
    CALL    aram_w
    li      r4, ARM_PAR + P_DONE
    mov     #0, r5
    CALL    aram_w
    li      r4, ARM_PAR + P_CA0
    mov     #0, r5
    CALL    aram_w
    li      r4, ARM_PAR + P_CA1
    mov     #0, r5
    CALL    aram_w
    li      r4, ARM_PAR + P_FIQN
    mov     #0, r5
    CALL    aram_w
    mov.l   @(12,r9), r0
    cmp/eq  #4, r0
    bf      at_n4
    li      r4, arm_many_on
    CALL    run_list
at_n4:
    CALL    g2_wait
    li      r1, TCNT0
    mov.l   @r1, r10            ! t0
    mov     #0, r4
    CALL    arm_reset
    li      r11, 3 * TICKS_S
    mov.l   @(12,r9), r12       ! mode
at_wait:
    mov     r12, r0
    cmp/eq  #1, r0
    bt      at_rd
    cmp/eq  #2, r0
    bt      at_wr
    cmp/eq  #3, r0
    bt      at_reg
    mov     #10, r4
    CALL    wait_ms
    bra     at_chk
    nop
at_rd:
    li      r1, ARAM + ARM_SCR
    mov     #64, r2
at_rd1:
    mov.l   @r1+, r0
    dt      r2
    bf      at_rd1
    bra     at_chk
    nop
at_wr:
    li      r1, ARAM + ARM_SCR
    li      r3, G2_FIFO
    mov     #64, r2
at_wr1:
    mov.l   @r3, r0
    tst     #0x11, r0
    bf      at_wr1
    mov.l   r2, @r1
    add     #4, r1
    dt      r2
    bf      at_wr1
    bra     at_chk
    nop
at_reg:
    li      r1, AICA_REG + 0x2800
    mov     #64, r2
at_rg1:
    mov.l   @r1, r0
    dt      r2
    bf      at_rg1
at_chk:
    li      r4, ARM_PAR + P_DONE
    CALL    aram_r
    mov     r0, r14
    li      r1, ARM_DONE_MAGIC
    cmp/eq  r1, r0
    bt      at_done
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r10, r1
    sub     r0, r1
    cmp/hs  r11, r1
    bf      at_wait
    bra     at_fin
    mov     #1, r13
at_done:
    mov     #0, r13
at_fin:
    li      r1, TCNT0
    mov.l   @r1, r0
    sub     r0, r10             ! ticks
    mov     #1, r4
    CALL    arm_reset
    mov.l   @(12,r9), r0
    cmp/eq  #4, r0
    bf      at_n4b
    li      r4, arm_many_off
    CALL    run_list
at_n4b:
    li      r4, ARM_PAR + P_CA0
    CALL    aram_r
    mov     r0, r11
    li      r4, ARM_PAR + P_CA1
    CALL    aram_r
    sub     r11, r0
    extu.w  r0, r11             ! samples (CA wraps at 65536)
    tst     r13, r13
    bt      at_ok
    mov     #0, r11
at_ok:
    li      r4, ARM_PAR + P_FIQN
    CALL    aram_r
    mov     r0, r12
    mov     r8, r0
    shll2   r0
    shll2   r0
    shll    r0
    li      r1, RES_ARM
    add     r0, r1
    mov.l   r11, @r1
    mov.l   r10, @(4,r1)
    mov.l   r12, @(8,r1)
    mov.l   r13, @(12,r1)
    mov.l   r14, @(16,r1)
    LEAVE
    .pool

! arm_pages: ARM1 (kernels) and ARM2 (load, FIQ) rows, reset state
arm_pages:
    ENTER
    mov     #0, r8              ! test
    mov     #3, r12             ! next row on ARM1
    mov     #3, r13             ! next row on ARM2
ap_l:
    mov     #AT_SZ, r0
    mul.l   r0, r8
    sts     macl, r9
    li      r1, arm_tests
    add     r1, r9              ! descriptor
    mov     r8, r0
    shll2   r0
    shll2   r0
    shll    r0
    li      r10, RES_ARM
    add     r0, r10             ! results
    li      r1, args
    mov     r9, r0
    add     #32, r0
    mov.l   r0, @r1             ! name
    mov.l   @r10, r0
    mov.l   r0, @(4,r1)         ! samples
    mov.l   @r10, r4
    li      r5, 51200           ! 512 ARM cycles per sample, x 100
    mov.l   @(4,r9), r6
    CALL    ratio
    li      r1, args
    mov.l   r0, @(8,r1)         ! cycles per iteration
    mov.l   @(4,r10), r4
    li      r5, 1
    li      r6, TICKS_MS
    CALL    ratio
    mov     r0, r11             ! SH-4 ms
    mov.l   @(24,r9), r0
    tst     r0, r0
    bf      ap_2
    li      r1, args
    mov.l   @(8,r9), r0
    mov.l   r0, @(12,r1)        ! instructions per iteration
    mov.l   @(4,r9), r6
    mov.l   @(8,r9), r0
    mul.l   r0, r6
    sts     macl, r6
    mov.l   @r10, r4
    li      r5, 51200
    CALL    ratio
    li      r1, args
    mov.l   r0, @(16,r1)        ! cycles per instruction
    mov.l   r11, @(20,r1)
    li      r4, fmt_arm1
    mov     #PG_ARM1, r5
    mov     r12, r6
    li      r7, C_WHITE
    CALL    emit
    bra     ap_n
    add     #1, r12
ap_2:
    li      r1, args
    mov.l   @(8,r10), r0
    mov.l   r0, @(12,r1)        ! FIQs
    mov.l   r11, @(16,r1)
    li      r4, fmt_arm2
    mov     #PG_ARM2, r5
    mov     r13, r6
    li      r7, C_WHITE
    CALL    emit
    add     #1, r13
ap_n:
    add     #1, r8
    mov     r8, r0
    cmp/eq  #ARM_NTESTS, r0
    bf      ap_l
    li      r8, RES_BOOT
    li      r1, args
    mov.l   @r8, r0
    mov.l   r0, @r1
    mov.l   @(12,r8), r0
    mov.l   r0, @(4,r1)
    mov.l   @(16,r8), r0
    mov.l   r0, @(8,r1)
    li      r4, fmt_boot1
    mov     #PG_ARM1, r5
    mov     #15, r6
    li      r7, C_GREEN
    CALL    emit
    li      r1, args
    mov.l   @(4,r8), r0
    mov.l   r0, @r1
    mov.l   @(8,r8), r0
    mov.l   r0, @(4,r1)
    li      r4, fmt_boot2
    mov     #PG_ARM1, r5
    mov     #16, r6
    li      r7, C_GREEN
    CALL    emit
    li      r4, fmt_arm_note
    mov     #PG_ARM1, r5
    mov     #18, r6
    li      r7, C_GREY
    CALL    emit_plain
    li      r4, fmt_arm_note2
    mov     #PG_ARM2, r5
    mov     #10, r6
    li      r7, C_GREY
    CALL    emit_plain
    LEAVE
    .pool

! ============================================================================
! 5. DMA and TA (the risky stage).  Rows on the DMA page from row 8:
!    name, cycles, cycles per byte, MB/s, result (Y data ok, N data wrong,
!    T timeout), attempts.  RES_DMA + 16 * test: cycles, result, extra, attempts
! ============================================================================
    .equ G2DMA,     0xA05F7800
    .equ G2APRO,    0xA05F78BC
    .equ SB_C2DSTAT, 0xA05F6800
    .equ SB_LMMODE0, 0xA05F6884
    .equ SAR2,      0xFFA00020
    .equ DMATCR2,   0xFFA00028
    .equ CHCR2,     0xFFA0002C
    .equ DMAOR,     0xFFA00040
    .equ TA_BASE,   0xA05F8000
    .equ DMA_TMO,   625000          ! 50 ms of TMU0
    .equ G2_LEN,    0x10000
    .equ CH2_LEN,   0x40000
    .equ TA_LEN,    0x40000         ! header + 8190 vertices + end of list
    .equ ND_TESTS,  6

dma_head:
    ENTER
    li      r4, fmt_dma_h
    mov     #PG_DMA, r5
    mov     #7, r6
    li      r7, C_CYAN
    CALL    emit_plain
    li      r4, fmt_dma_note
    mov     #PG_DMA, r5
    mov     #15, r6
    li      r7, C_GREY
    CALL    emit_plain
    LEAVE
    .pool

! dma_row(r4 = test): "RUNNING" before, the result after (drawn at once)
dma_running:
    ENTER
    mov     r4, r8
    li      r1, args
    mov     r8, r0
    shll2   r0
    shll    r0
    li      r2, dma_names
    add     r2, r0
    mov.l   r0, @r1
    li      r4, fmt_dma_run
    mov     #PG_DMA, r5
    mov     r8, r6
    add     #8, r6
    li      r7, C_ORANGE
    CALL    emit_plain
    mov     #PG_DMA, r4
    mov     r8, r5
    add     #8, r5
    CALL    draw_row
    LEAVE
    .pool

! dma_done(r4 = test, r5 = cycles, r6 = bytes, r7 = result char, attempts in dma_att)
dma_done:
    ENTER
    mov     r4, r8
    mov     r5, r9
    mov     r6, r10
    mov     r7, r11
    mov     r8, r0
    shll2   r0
    shll2   r0
    li      r1, RES_DMA
    add     r0, r1
    mov.l   r9, @r1
    mov.l   r11, @(4,r1)
    li      r2, dma_extra
    mov.l   @r2, r0
    mov.l   r0, @(8,r1)
    li      r2, dma_att
    mov.l   @r2, r0
    mov.l   r0, @(12,r1)
    li      r1, args
    mov     r8, r0
    shll2   r0
    shll    r0
    li      r2, dma_names
    add     r2, r0
    mov.l   r0, @r1
    mov.l   r9, @(4,r1)
    mov     r9, r4
    li      r5, 1000
    mov     r10, r6
    CALL    ratio
    li      r1, args
    mov.l   r0, @(8,r1)
    mov     r10, r4
    li      r5, 19949           ! MB/s x 100 at 199.49 MHz
    mov     r9, r6
    CALL    ratio
    li      r1, args
    mov.l   r0, @(12,r1)
    mov.l   r11, @(16,r1)
    li      r2, dma_att
    mov.l   @r2, r0
    mov.l   r0, @(20,r1)
    li      r4, fmt_dma
    mov     #PG_DMA, r5
    mov     r8, r6
    add     #8, r6
    li      r7, C_WHITE
    CALL    emit
    mov     #PG_DMA, r4
    mov     r8, r5
    add     #8, r5
    CALL    draw_row
    LEAVE
    .pool

! wait_ist(r4 = ISTNRM bit mask, r5 = start cycles) -> r0 = cycles, or -1
! after DMA_TMO TMU ticks
wait_ist:
    ENTER
    mov     r4, r8
    mov     r5, r9
    li      r1, TCNT0
    mov.l   @r1, r10
    li      r11, DMA_TMO
wi_l:
    li      r1, ISTNRM
    mov.l   @r1, r0
    tst     r8, r0
    bf      wi_got
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r10, r1
    sub     r0, r1
    cmp/hs  r11, r1
    bf      wi_l
    bra     wi_out
    mov     #-1, r0
wi_got:
    CALL    cyc_now
    sub     r9, r0
    li      r1, ISTNRM
    mov.l   r8, @r1
wi_out:
    LEAVE
    .pool

! g2dma(r4 = direction 0 to AICA / 1 from, r5 = system address (physical),
!   r6 = G2 address, r7 = length) -> r0 = cycles or -1; dma_att = attempts
!   (a second one after writing G2APRO if the first timed out)
g2dma:
    ENTER
    mov     r4, r8
    mov     r5, r9
    mov     r6, r10
    mov     r7, r11
    mov     #1, r12
g2d_try:
    li      r1, dma_att
    mov.l   r12, @r1
    li      r13, G2DMA
    mov     #0, r0
    mov.l   r0, @(20,r13)       ! EN = 0
    li      r1, ISTNRM
    li      r0, 0x8000
    mov.l   r0, @r1
    mov.l   r10, @r13           ! STAG
    mov.l   r9, @(4,r13)        ! STAR
    li      r0, 0x80000000
    or      r11, r0
    mov.l   r0, @(8,r13)        ! LEN (bit 31: stop at the end)
    mov.l   r8, @(12,r13)       ! DIR
    mov     #0, r0
    mov.l   r0, @(16,r13)       ! TSEL: CPU start
    mov     #1, r0
    mov.l   r0, @(20,r13)       ! EN
    CALL    cyc_now
    mov     r0, r14
    mov     #1, r0
    mov.l   r0, @(24,r13)       ! ST
    li      r4, 0x8000
    mov     r14, r5
    CALL    wait_ist
    mov     r0, r14
    cmp/eq  #-1, r0
    bf      g2d_out
    mov     #0, r0
    mov.l   r0, @(20,r13)       ! EN = 0 (abandon)
    mov     r12, r0
    cmp/eq  #2, r0
    bt      g2d_out
    li      r1, G2APRO          ! allow system memory addresses for G2 DMA
    li      r0, 0x4659404F
    mov.l   r0, @r1
    bra     g2d_try
    add     #1, r12
g2d_out:
    mov     r14, r0
    LEAVE
    .pool

! ch2dma(r4 = destination (SB address), r5 = source (physical), r6 = length)
!   -> r0 = cycles or -1; dma_extra = DMAOR after
ch2dma:
    ENTER
    mov     r4, r8
    mov     r5, r9
    mov     r6, r10
    li      r1, dma_att
    mov     #1, r0
    mov.l   r0, @r1
    li      r1, CHCR2
    mov     #0, r0
    mov.l   r0, @r1
    li      r1, DMAOR
    li      r0, 0x8201
    mov.l   r0, @r1
    li      r1, SAR2
    mov.l   r9, @r1
    li      r1, DMATCR2
    mov     r10, r0
    shlr2   r0
    shlr2   r0
    shlr    r0
    mov.l   r0, @r1
    li      r1, CHCR2
    li      r0, 0x12C1
    mov.l   r0, @r1
    li      r1, SB_C2DSTAT
    mov.l   r8, @r1
    mov.l   r10, @(4,r1)        ! SB_C2DLEN
    li      r2, ISTNRM
    li      r0, 0x80000
    mov.l   r0, @r2
    CALL    cyc_now
    mov     r0, r11
    li      r1, SB_C2DSTAT
    mov     #1, r0
    mov.l   r0, @(8,r1)         ! SB_C2DST
    li      r4, 0x80000
    mov     r11, r5
    CALL    wait_ist
    mov     r0, r11
    li      r1, DMAOR
    mov.l   @r1, r0
    li      r1, dma_extra
    mov.l   r0, @r1
    li      r1, CHCR2
    mov     #0, r0
    mov.l   r0, @r1
    mov     r11, r0
    LEAVE
    .pool

! ta_init: TA reset, buffers, LIST_INIT (opaque OPBs 16 words, 20 x 15 tiles)
ta_init:
    li      r1, TA_BASE
    mov     #1, r0
    mov.l   r0, @(8,r1)         ! SOFTRESET: TA
    mov     #0, r0
    mov.l   r0, @(8,r1)
    li      r1, TA_BASE + 0x124
    li      r0, 0x600000
    mov.l   r0, @r1             ! TA_OL_BASE
    li      r0, 0x700000
    mov.l   r0, @(4,r1)         ! TA_ISP_BASE
    li      r0, 0x680000
    mov.l   r0, @(8,r1)         ! TA_OL_LIMIT
    li      r0, 0x780000
    mov.l   r0, @(12,r1)        ! TA_ISP_LIMIT
    li      r0, (14 << 16) | 19
    mov.l   r0, @(24,r1)        ! TA_GLOB_TILE_CLIP (0x13C)
    li      r0, 0x00100002
    mov.l   r0, @(28,r1)        ! TA_ALLOC_CTRL (0x140)
    li      r2, TA_BASE + 0x164
    li      r0, 0x604B00
    mov.l   r0, @r2             ! TA_NEXT_OPB_INIT
    li      r0, 0x80000000
    mov.l   r0, @(32,r1)        ! TA_LIST_INIT (0x144)
    mov.l   @(32,r1), r0        ! (read back, as the hardware wants)
    li      r1, ISTNRM
    mov     #-128, r0
    extu.b  r0, r0
    rts
    mov.l   r0, @r1
    .pool

! ta_build: the list at TA_BUF (P1, write-through): polygon header, 2730
! strips of 3 vertices off screen, end of list
ta_build:
    li      r1, TA_BUF
    li      r0, 0x80800002
    mov.l   r0, @r1
    li      r0, 0x80000000
    mov.l   r0, @(4,r1)
    li      r0, 0x20800000
    mov.l   r0, @(8,r1)
    mov     #0, r0
    mov.l   r0, @(12,r1)
    mov.l   r0, @(16,r1)
    mov.l   r0, @(20,r1)
    mov.l   r0, @(24,r1)
    mov.l   r0, @(28,r1)
    add     #32, r1
    li      r2, 2730
    li      r3, 0xC2800000      ! x = -64
    li      r4, 0xC2000000      ! y = -32
    li      r5, 0x3F800000      ! z = 1
    li      r6, 0xFFFF0000      ! colour
tb_l:
    mov     #3, r7
tb_v:
    li      r0, 0xE0000000
    mov     #1, r8
    cmp/eq  r8, r7
    bf      tb_ne
    li      r0, 0xF0000000      ! end of strip
tb_ne:
    mov.l   r0, @r1
    mov.l   r3, @(4,r1)
    mov.l   r4, @(8,r1)
    mov.l   r5, @(12,r1)
    mov     #0, r0
    mov.l   r0, @(16,r1)
    mov.l   r0, @(20,r1)
    mov.l   r6, @(24,r1)
    mov.l   r0, @(28,r1)
    add     #32, r1
    dt      r7
    bf      tb_v
    dt      r2
    bf      tb_l
    mov     #8, r2
    mov     #0, r0
tb_e:
    mov.l   r0, @r1
    dt      r2
    bf/s    tb_e
    add     #4, r1
    rts
    nop
    .pool

! ta_sq -> r0 = cycles until the opaque end-of-list interrupt (store queues)
ta_sq:
    ENTER
    CALL    ta_init
    li      r1, QACR0
    mov     #0x10, r0
    mov.l   r0, @r1
    mov.l   r0, @(4,r1)
    CALL    cyc_now
    mov     r0, r14
    li      r1, TA_BUF
    li      r2, 0xE0000000
    li      r3, TA_LEN / 32
ts_l:
    mov.l   @r1+, r0
    mov.l   r0, @r2
    mov.l   @r1+, r0
    mov.l   r0, @(4,r2)
    mov.l   @r1+, r0
    mov.l   r0, @(8,r2)
    mov.l   @r1+, r0
    mov.l   r0, @(12,r2)
    mov.l   @r1+, r0
    mov.l   r0, @(16,r2)
    mov.l   @r1+, r0
    mov.l   r0, @(20,r2)
    mov.l   @r1+, r0
    mov.l   r0, @(24,r2)
    mov.l   @r1+, r0
    mov.l   r0, @(28,r2)
    pref    @r2
    dt      r3
    bf/s    ts_l
    add     #32, r2
    CALL    cyc_now
    sub     r14, r0
    li      r1, dma_extra       ! cycles to push the list
    mov.l   r0, @r1
    mov     #-128, r4
    extu.b  r4, r4
    mov     r14, r5
    CALL    wait_ist
    LEAVE
    .pool

! ta_st -> r0: the same with plain 32-bit stores to the TA FIFO (P2)
ta_st:
    ENTER
    CALL    ta_init
    CALL    cyc_now
    mov     r0, r14
    li      r1, TA_BUF
    li      r2, 0xB0000000
    li      r3, TA_LEN / 4
tt_l:
    mov.l   @r1+, r0
    mov.l   r0, @r2
    dt      r3
    bf/s    tt_l
    add     #4, r2
    CALL    cyc_now
    sub     r14, r0
    li      r1, dma_extra
    mov.l   r0, @r1
    mov     #-128, r4
    extu.b  r4, r4
    mov     r14, r5
    CALL    wait_ist
    LEAVE
    .pool

! ta_dma -> r0: the list by CH2 DMA to the TA FIFO
ta_dma:
    ENTER
    CALL    ta_init
    CALL    cyc_now
    mov     r0, r14
    li      r4, 0x10000000
    li      r5, TA_BUF & 0x1FFFFFFF
    li      r6, TA_LEN
    CALL    ch2dma
    mov     r0, r1
    cmp/eq  #-1, r0
    bt      tdm_out
    mov     #-128, r4
    extu.b  r4, r4
    mov     r14, r5
    CALL    wait_ist
tdm_out:
    LEAVE
    .pool

! result_of(r4 = cycles or -1, r5 = data ok) -> r0 = 'T', 'Y' or 'N'
result_of:
    mov     r4, r0
    cmp/eq  #-1, r0
    bf      ro_d
    rts
    mov     #84, r0             ! T
ro_d:
    tst     r5, r5
    bt      ro_n
    rts
    mov     #89, r0             ! Y
ro_n:
    rts
    mov     #78, r0             ! N

dma_section:
    ENTER
    ! source pattern through P2 (no cache)
    li      r1, DMA_SRC + P2OFS
    li      r2, CH2_LEN / 4
    li      r3, 0xA5A50000
ds_f:
    mov.l   r3, @r1
    add     #1, r3
    dt      r2
    bf/s    ds_f
    add     #4, r1
    ! 0: G2 DMA to sound RAM
    mov     #5, r4
    mov     #0, r5
    CALL    diag_where
    mov     #0, r4
    CALL    dma_running
    mov     #0, r4
    li      r5, DMA_SRC & 0x1FFFFFFF
    li      r6, 0x00800000 + ARM_SCR
    li      r7, G2_LEN
    CALL    g2dma
    mov     r0, r9
    li      r4, ARM_SCR
    CALL    aram_r
    li      r1, DMA_SRC + P2OFS
    mov.l   @r1, r1
    cmp/eq  r1, r0
    movt    r10
    li      r4, ARM_SCR + G2_LEN - 4
    CALL    aram_r
    li      r1, DMA_SRC + P2OFS + G2_LEN - 4
    mov.l   @r1, r1
    cmp/eq  r1, r0
    movt    r0
    and     r0, r10
    mov     r9, r4
    mov     r10, r5
    CALL    result_of
    mov     r0, r7
    mov     #0, r4
    mov     r9, r5
    li      r6, G2_LEN
    CALL    dma_done
    ! 1: G2 DMA from sound RAM (to DMA_SRC + 0x40000, zeroed first)
    mov     #5, r4
    mov     #1, r5
    CALL    diag_where
    li      r1, DMA_SRC + P2OFS + CH2_LEN
    li      r2, G2_LEN / 4
    mov     #0, r0
ds_z:
    mov.l   r0, @r1
    dt      r2
    bf/s    ds_z
    add     #4, r1
    mov     #1, r4
    CALL    dma_running
    mov     #1, r4
    li      r5, (DMA_SRC & 0x1FFFFFFF) + CH2_LEN
    li      r6, 0x00800000 + ARM_SCR
    li      r7, G2_LEN
    CALL    g2dma
    mov     r0, r9
    li      r1, DMA_SRC + P2OFS
    li      r2, DMA_SRC + P2OFS + CH2_LEN
    mov.l   @r1, r0
    mov.l   @r2, r3
    cmp/eq  r3, r0
    movt    r10
    li      r1, DMA_SRC + P2OFS + G2_LEN - 4
    li      r2, DMA_SRC + P2OFS + CH2_LEN + G2_LEN - 4
    mov.l   @r1, r0
    mov.l   @r2, r3
    cmp/eq  r3, r0
    movt    r0
    and     r0, r10
    mov     r9, r4
    mov     r10, r5
    CALL    result_of
    mov     r0, r7
    mov     #1, r4
    mov     r9, r5
    li      r6, G2_LEN
    CALL    dma_done
    ! 2: CH2 DMA to texture memory (64-bit path)
    mov     #5, r4
    mov     #2, r5
    CALL    diag_where
    mov     #2, r4
    CALL    dma_running
    li      r1, SB_LMMODE0
    mov     #0, r0
    mov.l   r0, @r1
    li      r4, 0x11400000
    li      r5, DMA_SRC & 0x1FFFFFFF
    li      r6, CH2_LEN
    CALL    ch2dma
    mov     r0, r9
    li      r1, 0xA4400000
    mov.l   @r1, r0
    li      r1, DMA_SRC + P2OFS
    mov.l   @r1, r1
    cmp/eq  r1, r0
    movt    r10
    li      r1, 0xA4400000 + CH2_LEN - 4
    mov.l   @r1, r0
    li      r1, DMA_SRC + P2OFS + CH2_LEN - 4
    mov.l   @r1, r1
    cmp/eq  r1, r0
    movt    r0
    and     r0, r10
    mov     r9, r4
    mov     r10, r5
    CALL    result_of
    mov     r0, r7
    mov     #2, r4
    mov     r9, r5
    li      r6, CH2_LEN
    CALL    dma_done
    ! 3-5: TA input: store queues, CH2 DMA, plain stores (last: most likely
    ! to upset the bus)
    CALL    ta_build
    mov     #3, r8
ds_ta:
    mov     #5, r4
    mov     r8, r5
    CALL    diag_where
    mov     r8, r4
    CALL    dma_running
    li      r1, dma_att
    mov     #1, r0
    mov.l   r0, @r1
    mov     r8, r0
    cmp/eq  #3, r0
    bf      ds_t4
    CALL    ta_sq
    bra     ds_tr
    nop
ds_t4:
    cmp/eq  #4, r0
    bf      ds_t5
    CALL    ta_dma
    bra     ds_tr
    nop
ds_t5:
    CALL    ta_st
ds_tr:
    mov     r0, r9
    mov     r9, r4
    mov     #1, r5
    CALL    result_of
    mov     r0, r7
    mov     r8, r4
    mov     r9, r5
    li      r6, TA_LEN
    CALL    dma_done
    add     #1, r8
    mov     r8, r0
    cmp/eq  #ND_TESTS, r0
    bf      ds_ta
    LEAVE
    .pool

! ============================================================================
! Data
! ============================================================================
    .align 4
args:       .space 32
kt:         .space 16
kcyc:       .space 4 * NRUNS
ktick:      .space 4 * NRUNS
kp_sum:     .space 16              ! PMC cycles (lo, hi), TMU ticks (lo, hi)
kextra:     .long 0
irq_count:  .long 0
trap_count: .long 0
fpu_traps:  .long 0
pmc_ok:     .long 0
rd_ptr:     .long 0
dsp_stray:  .long 0, 0
dma_att:    .long 0
dma_extra:  .long 0
cur_page:   .long 0
cur_stage:  .long 5
mode_names: .ascii "VGA NTSCPAL "
dma_names:  .ascii "G2 TO  "
            .byte 0
            .ascii "G2 FROM"
            .byte 0
            .ascii "CH2 TEX"
            .byte 0
            .ascii "TA SQ  "
            .byte 0
            .ascii "TA DMA "
            .byte 0
            .ascii "TA STR "
            .byte 0
    .align 4
page_sub:
    .long sub_clock, sub_dsp1, sub_dsp2, sub_dsp3, sub_mrd, sub_mwr, sub_cache
    .long sub_cpu, sub_fpu, sub_fpu2, sub_arm1, sub_arm2, sub_dma
page_hdr:
    .long 0, hdr_dsp, hdr_dsp, hdr_dsp, hdr_k, hdr_k, hdr_k
    .long hdr_k, hdr_k, hdr_k, hdr_arm1, hdr_arm2, hdr_k

fmt_title:  .asciz "ILLBLEED HW PROBE 4  V4.000  PAGE %2D/%2D"
fmt_foot:   .asciz "PHOTOGRAPH EVERY PAGE (CK = ROW CHECK)"
fmt_blank:  .asciz " "
sub_clock:  .asciz "CLOCK: CPU, TMU0, VBLANK VS AICA RTC"
sub_dsp1:   .asciz "AICA DSP REDO 1/3: HW VS OUR MODEL"
sub_dsp2:   .asciz "AICA DSP REDO 2/3"
sub_dsp3:   .asciz "AICA DSP REDO 3/3, MEMS, STRAY"
sub_mrd:    .asciz "MEMORY READS (CPU CYCLES)"
sub_mwr:    .asciz "MEMORY WRITES, STORE QUEUES"
sub_cache:  .asciz "CACHE, CODE FETCH, MEMCPY"
sub_cpu:    .asciz "SH-4 INTEGER PIPELINE"
sub_fpu:    .asciz "SH-4 FPU SINGLE PRECISION"
sub_fpu2:   .asciz "FPU DOUBLE, FMOV, TRAPA, IRQ"
sub_arm1:   .asciz "ARM7 KERNELS (512 CYC PER SAMPLE)"
sub_arm2:   .asciz "ARM7 UNDER SH-4 LOAD, FIQ"
sub_dma:    .asciz "G2 NO-WAIT, DMA, TA (RISKY)"
hdr_dsp:    .asciz "ID NAME             HW   OURS M"
hdr_k:      .asciz "NAME      CYC/IT   U  MIN/OP  MED/OP"
hdr_arm1:   .asciz "NAME    SAMPLS   CYC/IT IN   CPI   MS"
hdr_arm2:   .asciz "NAME    SAMPLS   CYC/IT    FIQS    MS"
fmt_dsp:    .asciz "%2D %12A %6X %6X %1C"
fmt_stray:  .asciz "STRAY %6D FIRST %6X EXP %4D"
fmt_k:      .asciz "%7A %8.2D %3D %7.2D %7.2D"
fmt_kchk:   .asciz "PMC %1D  PMC CYC PER TMU TICK %8.4D"
fmt_irq:    .asciz "IRQ %5D CYC/IRQ %7.2S TRAP %6D"
fmt_arm1:   .asciz "%7A %6D %8.2D %2D %5.2D %4D"
fmt_arm2:   .asciz "%7A %6D %8.2D %7D %5D"
fmt_boot1:  .asciz "RESET CPSR %8X BOOTS %3D/%3D"
fmt_boot2:  .asciz "RESET R13 %8X R14 %8X"
fmt_arm_note: .asciz "SAMPLS 0 = NO ANSWER IN 3 S"
fmt_arm_note2: .asciz "ALU16 KERNEL; COMPARE ARM1 ROW ALU16"
fmt_dma_h:  .asciz "TEST       CYCLES   CYC/B    MB/S OK"
fmt_dma_run: .asciz "%7A RUNNING ..."
fmt_dma:    .asciz "%7A %9D %7.3D %7.2D %1C%1D"
fmt_dma_note: .asciz "STUCK ON RUNNING: PHOTO + REPORT ROW"
fmt_progress: .asciz "MEASURING %3D OF %3D S ..."
fmt_clk_wait: .asciz "(WHOLE DISC: ABOUT 3.5 MIN)"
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
fmt_clk13:  .asciz "PMC RUNS %1D (0: CYCLES = TMU X 16)"

    .align 4
    .include "probe4_data.s"
    .include "dsp_expect4.s"
    .include "probe4_kernels.s"

    .assert end_of_program <= DIAG_SAVE - 0xA0000000 + 0x80000000, "program overlaps DIAG_SAVE"
end_of_program:
