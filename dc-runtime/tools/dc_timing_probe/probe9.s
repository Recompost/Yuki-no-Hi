! ============================================================================
! Dreamcast hardware probe disc 9 (1ST_READ.BIN, entered at 0x8C010000)
!
! Original work, MIT licence (part of the game repository).  Build with build9.py, which
! runs probe9_gen.py.  The QR encoder (dclib/qr.s) follows Project Nayuki's
! QR Code generator (MIT); see THIRD_PARTY_NOTICES.md.
!
! Disc 8 fixed most of the TSP's arithmetic from raw pixels, but its targets
! under 32 rows had no tiles (a generator bug), so blending and dither went
! unmeasured.  Disc 9 renders those at whole tiles (the generator now checks
! every render's tile clip and region array at build time), plus a fog blend
! and interpolation test, bilinear at 32x and 4x, HALF_OFFSET bit by bit and
! the 1555 RGB expansion; it scans 5 MB of VRAM for what the TA writes with
! TA_ALLOC_CTRL bit 20 clear and set, and times vblank against the RTC.
!
! Changes from probe8.s: pages "D9", payload "D9RS"; vbl_rtc and vram_scan
! (case functions, called by the CALL op).
!
! Entry: as probe5.s (SR.BL = 1, dead VBR, caches off; see dclib/hw.s).
! Interrupts stay masked; everything is polled.
! ============================================================================

    .equ STACK_TOP,   0x8CFF0000
    .equ INFO,        0x8C0BFF00   ! +0 magic, +28 screens drawn, +32 version,
                                   ! +44 text pages (0), +56 screen (page * 2),
                                   ! +60 auto pass done, +64 page bytes, +68 length,
                                   ! +76 QR size, +80 QR matrix, +88 raw payload,
                                   ! +92 its length, +96 compressed, +100 its
                                   ! length, +104 pages, +108 dump bytes,
                                   ! +112 wrong hash ops, +116 case running
    .equ INFO2,       INFO + 64    ! (mov.l displacements end at 60)
    .equ RES_BASE,    0x8C400000
    .equ DUMP_BUF,    0x8C410000   ! up to 0x8C800000 (DEBUG_DUMP)
    .equ RAW_BUF,     0x8C800000
    .equ LZ_BUF,      0x8CC00000
    .equ PAGES,       0x8CE00000   ! 1 KB per page (its bytes)
    .equ MATS,        0x8C600000   ! QR matrices, QR_SIZE^2 bytes per page (190 pages)
    .equ CH2_P2BUF,   0xACF00000
    .equ ZERO_BUF,    0xACF80000   ! 64 KB of zeros (G2 DMA source)
    .equ MAGIC_RUN,   0x204E5552
    .equ MAGIC_DONE,  0x454E4F44
    .equ VERSION,     0x0900
    .equ FORMAT,      1            ! page header format byte

    .equ DUMP_BUDGET, 0x1E0000     ! bytes of dumped blocks in the payload (to MATS)
    .equ FULL_DUMP,   1            ! every block of every hash
    .equ DEBUG_DUMP,  0            ! -D DEBUG_DUMP=1 -D DUMP_BUDGET=0x3E0000: every
                                   ! block of every hash, no QR pages (harness /
                                   ! Flycast runs; qr_decode6.py --images)
    .equ FIRST_CASE,  1            ! debug runs: -D FIRST_CASE / LAST_CASE
    .equ LAST_CASE,   9999
    .equ LZ_WIN,      1024
    .equ RTC_LO,      0xA0710004   ! RTC seconds, low 16 bits
    .equ SCAN_HITS,   64           ! vram_scan: (address, value) pairs kept
    .equ PAGE_FIELDS, 30           ! each QR page 0.5 s (60 Hz) / 0.6 s (50 Hz)
    .equ AUTO,        0            ! -D AUTO=1: emulator run, every page once
    .equ AUTO_HOLD,   6
    .equ CRASH_AT,    0
    .equ CRASH_HOLD,  240

    .equ TEXT_X0,     0
    .equ TEXT_Y0,     0
    .equ CCR_A,       0x0909
    .equ TICKS_MS,    12500
    .equ PMCR1,       0xFF000084
    .equ PMCTR1L,     0xFF100008
    .equ FPSCR_STD,   0x00040000
    .equ AICA_REG,    0xA0700000
    .equ ARAM,        0xA0800000
    .equ G2_FIFO,     0xA05F688C
    .equ ISTERR,      0xA05F6908
    .equ SAR2,        0xFFA00020
    .equ DMATCR2,     0xFFA00028
    .equ CHCR2,       0xFFA0002C
    .equ DMAOR,       0xFFA00040
    .equ SB_C2DSTAT,  0xA05F6800
    .equ SB_LMMODE0,  0xA05F6884
    .equ G2DMA,       0xA05F7800
    .equ DMA_TMO,     625000       ! 50 ms of TMU0
    .equ C_RED,       0xF800
    .equ C_ORANGE,    0xFC00

    .include "dclib/hw.s"
    .include "dclib/macros.s"
    .include "qr_tables.s"
    .equ QR_SCALE,    4
    .equ QR_X,        (640 - (QR_SIZE + 8) * QR_SCALE) // 2
    .equ QR_Y,        20
    .equ PHDR,        12           ! page header bytes
    .equ PDATA,       QR_CAP - PHDR
    .equ QR_MAT_SZ,   QR_SIZE * QR_SIZE

    .org 0x8C010000
start:
    DIAG_ENTRY
    li      r15, STACK_TOP
    CALL    diag_install        ! stage 1: diag VBR, SR.BL = 0, IMASK 15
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
    mov.l   r0, @(44,r1)
    mov.l   r0, @(56,r1)
    mov.l   r0, @(60,r1)
    li      r0, VERSION
    mov.l   r0, @(32,r1)
    li      r1, res_ptr
    li      r0, RES_BASE
    mov.l   r0, @r1
    li      r1, dump_ptr
    li      r0, DUMP_BUF
    mov.l   r0, @r1
    ! case 0: the PVR registers as the boot ROM and bootstrap left them
    ! (PT_ALPHA_REF first of all), before anything here writes the PVR
    mov     #0, r4
    CALL    run_case
    CALL    video_init
    CALL    diag_fb_ready
    mov     #2, r4
    CALL    diag_stage
    CRASHPOINT 2
    li      r4, CCR_A
    CALL    ccr_set + P2OFS
    mov     #3, r4
    CALL    diag_stage
    CALL    tmu_init
    CALL    pm_start
    CALL    pmc_check
    mov     #4, r4
    CALL    diag_stage
    li      r1, diag_hook
    li      r0, crash_show
    mov.l   r0, @r1
    li      r4, ZERO_BUF
    mov     #0, r5
    li      r6, 0x10000 / 4
    CALL    fill_words
    li      r4, aica_init_list
    CALL    run_list
    CALL    progress_init
    mov     #6, r4
    CALL    diag_stage
    CRASHPOINT 3
    li      r1, TCNT0
    mov.l   @r1, r0
    li      r1, t_start
    mov.l   r0, @r1
    mov     #1, r8
main_loop:
    li      r0, NCASES
    cmp/hs  r0, r8
    bt      main_done
    li      r1, INFO2
    mov.l   r8, @(52,r1)
    mov     r8, r4
    mov     #0, r5
    CALL    diag_where
    li      r0, FIRST_CASE      ! (debug runs: a range of cases; the others
    cmp/hs  r0, r8              ! keep their result words, as zeros)
    bf      ml_skip
    li      r0, LAST_CASE
    cmp/hi  r0, r8
    bt      ml_skip
    mov     r8, r4
    CALL    run_case
    bra     ml_next
    nop
ml_skip:
    li      r1, case_nres
    mov     r8, r0
    shll2   r0
    mov.l   @(r0,r1), r9
ml_z:
    tst     r9, r9
    bt      ml_next
    mov     #0, r4
    CALL    res_put
    bra     ml_z
    add     #-1, r9
ml_next:
    mov     r8, r4
    CALL    progress_draw
    bra     main_loop
    add     #1, r8
main_done:
    CRASHPOINT 4
    mov     #7, r4
    CALL    diag_stage
    CALL    build_payload
    li      r0, DEBUG_DUMP
    tst     r0, r0
    bf      dbg_done
    CALL    make_pages
    li      r1, INFO
    li      r0, MAGIC_DONE
    mov.l   r0, @r1
all_done:                       ! (emulator runs put a breakpoint here)
    nop
    mov     #8, r4
    CALL    diag_stage
    CALL    show_loop
    bra     all_done
    nop
dbg_done:                       ! DEBUG_DUMP: no pages; DONE and "auto pass done"
    li      r1, INFO
    li      r0, MAGIC_DONE
    mov.l   r0, @r1
    mov     #1, r0
    mov.l   r0, @(60,r1)
dbg_halt:
    bra     dbg_halt
    nop
    .pool

    .include "dclib/sys.s"
    .include "dclib/video.s"
    .include "dclib/text.s"
    .include "dclib/diag.s"
    .include "dclib/qr.s"

! ============================================================================
! Timing helpers (as probe5.s)
! ============================================================================
pm_start:
    li      r1, PMCR1
    mov     #0, r0
    mov.w   r0, @r1
    li      r0, 0x2000
    mov.w   r0, @r1
    li      r0, 0xC023
    rts
    mov.w   r0, @r1
    .pool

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

! wait_ticks(r4 = TMU0 ticks).  r0-r3.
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

wait_ms:
    li      r1, TICKS_MS
    mul.l   r1, r4
    li      r0, wait_ticks
    jmp     @r0
    sts     macl, r4
    .pool

! fnv(r4 = bytes, r5 = n, r6 = h) -> r0 = FNV-1a 32 continued from h
fnv:
    mov     r6, r0
    li      r3, 0x01000193
    tst     r5, r5
    bt      fv_out
fv_l:
    mov.b   @r4+, r1
    extu.b  r1, r1
    xor     r1, r0
    mul.l   r3, r0
    dt      r5
    bf/s    fv_l
    sts     macl, r0
fv_out:
    rts
    nop
    .pool

! copy_words(r4 = dst, r5 = src, r6 = n), fill_words(r4 = dst, r5 = value, r6 = n)
copy_words:
    tst     r6, r6
    bt      cw_out
cw_l:
    mov.l   @r5+, r0
    mov.l   r0, @r4
    dt      r6
    bf/s    cw_l
    add     #4, r4
cw_out:
    rts
    nop

fill_words:
    tst     r6, r6
    bt      fw_out
fw_l:
    mov.l   r5, @r4
    dt      r6
    bf/s    fw_l
    add     #4, r4
fw_out:
    rts
    nop

! res_put(r4 = value): append to the result area.  r1, r2.
res_put:
    li      r1, res_ptr
    mov.l   @r1, r2
    mov.l   r4, @r2
    add     #4, r2
    rts
    mov.l   r2, @r1
    .pool

! ============================================================================
! The case interpreter (op words: see probe6_gen.py, probe7_gen.py)
! ============================================================================
run_case:
    ENTER
    li      r1, cur_case
    mov.l   r4, @r1
    li      r1, case_tab
    mov     r4, r0
    shll2   r0
    mov.l   @(r0,r1), r8
    mov     #0, r9
rc_loop:
    li      r1, cur_op
    mov.l   r9, @r1
    add     #1, r9
    mov.l   @r8+, r0
    tst     r0, r0
    bt      rc_done
    cmp/eq  #1, r0
    bt      rc_reg
    cmp/eq  #2, r0
    bt      rc_copy
    cmp/eq  #3, r0
    bt      rc_fill
    cmp/eq  #4, r0
    bt      rc_ta
    cmp/eq  #5, r0
    bt      rc_yuv
    cmp/eq  #6, r0
    bt      rc_render
    cmp/eq  #7, r0
    bt      rc_hash
    cmp/eq  #8, r0
    bt      rc_read
    cmp/eq  #9, r0
    bt      rc_dread
    cmp/eq  #10, r0
    bt      rc_wait
    cmp/eq  #16, r0
    bt      rc_call
    trapa   #0x22               ! bad op word: the exception screen says where
rc_done:
    LEAVE
rc_reg:
    mov.l   @r8+, r1
    mov.l   @r8+, r2
    bra     rc_loop
    mov.l   r2, @r1
rc_copy:
    mov.l   @r8+, r4
    mov.l   @r8+, r5
    mov.l   @r8+, r6
    CALL    copy_words
    bra     rc_loop
    nop
rc_fill:
    mov.l   @r8+, r4
    mov.l   @r8+, r5
    mov.l   @r8+, r6
    CALL    fill_words
    bra     rc_loop
    nop
rc_ta:
    mov.l   @r8+, r4
    mov.l   @r8+, r5
    mov.l   @r8+, r6
    li      r7, 0xE0000000
    CALL    sq_send
    li      r1, ISTERR
    mov.l   @r1, r4
    mov.l   r4, @r1             ! (clears what was set)
    CALL    res_put
    bra     rc_loop
    nop
rc_yuv:
    mov.l   @r8+, r4
    mov.l   @r8+, r5
    mov     #0x40, r6
    li      r7, 0xE0800000
    CALL    sq_send
    li      r1, PVR + 0x150
    mov.l   @r1, r4
    CALL    res_put
    bra     rc_loop
    nop
rc_render:
    mov.l   @r8+, r4
    mov.l   @r8+, r5
    CALL    do_render
    bra     rc_loop
    nop
rc_hash:
    mov     r8, r4
    CALL    do_hash
    bra     rc_loop
    add     #20, r8
rc_read:
    mov.l   @r8+, r1
    mov.l   @r1, r4
    CALL    res_put
    bra     rc_loop
    nop
rc_dread:
    mov.l   @r8+, r1
    bra     rc_loop
    mov.l   @r1, r0
rc_wait:
    mov.l   @r8+, r4
    CALL    wait_ticks
    bra     rc_loop
    nop
rc_call:
    mov.l   @r8+, r12           ! function
    mov.l   @r8+, r13           ! result words
    mov.l   @r8+, r4
    mov.l   @r8+, r5
    mov.l   @r8+, r6
    li      r1, res_ptr
    mov.l   @r1, r7
    jsr     @r12
    nop
    li      r1, res_ptr
    mov.l   @r1, r0
    shll2   r13
    add     r13, r0
    bra     rc_loop
    mov.l   r0, @r1
    .pool

! ============================================================================
! vbl_rtc(r4 = vblanks, r7 = results): 5 words.  The CPU cycles (cyc_now) and
! TMU0 ticks over r4 vblank-ins; then, between two RTC second edges, the
! vblank-ins counted and the cycles and TMU0 ticks (-1 if the RTC does not
! tick within 1.5 s).  How fast the console's video and timers run against
! its own clock.
! ============================================================================
vbl_rtc:
    ENTER
    mov     r7, r12
    mov     r4, r13
    CALL    wait_vbl            ! (sync to a vblank)
    CALL    cyc_now
    mov     r0, r10
    li      r1, TCNT0
    mov.l   @r1, r11
vr_l:
    CALL    wait_vbl
    dt      r13
    bf      vr_l
    CALL    cyc_now
    sub     r10, r0
    mov.l   r0, @r12
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r11, r1
    sub     r0, r1
    mov.l   r1, @(4,r12)
    li      r9, RTC_LO
    mov.l   @r9, r8
    li      r1, TCNT0
    mov.l   @r1, r11
vr_w1:                          ! wait for the seconds to change
    mov.l   @r9, r0
    cmp/eq  r8, r0
    bf      vr_e1
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r11, r2
    sub     r0, r2
    li      r3, 18750000
    cmp/hs  r3, r2
    bf      vr_w1
    bra     vr_to
    nop
vr_e1:
    mov     r0, r8
    CALL    cyc_now
    mov     r0, r10
    li      r1, TCNT0
    mov.l   @r1, r11
    mov     #0, r14
    li      r1, ISTNRM
    mov     #8, r0
    mov.l   r0, @r1             ! (a pending vblank-in does not count)
vr_w2:                          ! count vblank-ins until the next change
    li      r1, ISTNRM
    mov.l   @r1, r0
    tst     #8, r0
    bt      vr_nv
    mov     #8, r0
    mov.l   r0, @r1
    add     #1, r14
vr_nv:
    mov.l   @r9, r0
    cmp/eq  r8, r0
    bf      vr_e2
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r11, r2
    sub     r0, r2
    li      r3, 18750000
    cmp/hs  r3, r2
    bf      vr_w2
    bra     vr_to
    nop
vr_e2:
    CALL    cyc_now
    sub     r10, r0
    mov.l   r0, @(12,r12)
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r11, r1
    sub     r0, r1
    mov.l   r1, @(16,r12)
    bra     vr_out
    mov.l   r14, @(8,r12)
vr_to:
    mov     #-1, r0
    mov.l   r0, @(8,r12)
    mov.l   r0, @(12,r12)
    mov.l   r0, @(16,r12)
vr_out:
    LEAVE
    .pool

! ============================================================================
! vram_scan(r4 = first address, r5 = words, r6 = pattern, r7 = results):
! 1 + 2 x SCAN_HITS words: how many words differ from the pattern, then the
! first SCAN_HITS (address, value) pairs (unused pairs -1).
! ============================================================================
vram_scan:
    ENTER
    mov     r7, r12
    mov     r7, r1
    add     #4, r1
    li      r2, SCAN_HITS * 2
    mov     #-1, r0
vs_f:
    mov.l   r0, @r1
    dt      r2
    bf/s    vs_f
    add     #4, r1
    mov     #0, r10             ! count
    mov     r7, r11
    add     #4, r11             ! next pair
    li      r9, SCAN_HITS
vs_l:
    tst     r5, r5
    bt      vs_out
    mov.l   @r4, r0
    cmp/eq  r6, r0
    bt      vs_n
    add     #1, r10
    tst     r9, r9
    bt      vs_n
    mov.l   r4, @r11
    mov.l   r0, @(4,r11)
    add     #8, r11
    add     #-1, r9
vs_n:
    add     #-1, r5
    bra     vs_l
    add     #4, r4
vs_out:
    mov.l   r10, @r12
    LEAVE
    .pool

! sq_send(r4 = data (32-byte units), r5 = bytes, r6 = ISTNRM mask to wait
! for (all bits), r7 = store queue base: 0xE0000000 TA polygons,
! 0xE0800000 YUV) -> results: push cycles, cycles until every mask bit is
! set (or -1 after 50 ms)
sq_send:
    ENTER
    mov     r4, r8
    mov     r5, r9
    mov     r6, r10
    mov     r7, r11
    li      r1, ISTNRM
    mov.l   r10, @r1
    li      r1, QACR0
    mov     #0x10, r0           ! area 4 (0x10000000)
    mov.l   r0, @r1
    mov.l   r0, @(4,r1)
    CALL    cyc_now
    mov     r0, r12
    mov     r9, r3
    shlr2   r3
    shlr2   r3
    shlr    r3                  ! units
    mov     r11, r2
    li      r6, 0x000FFFE0
    or      r11, r6             ! keep the address within 1 MB of the base
    tst     r3, r3
    bt      sq_pushed
sq_l:
    mov.l   @r8+, r0
    mov.l   r0, @r2
    mov.l   @r8+, r0
    mov.l   r0, @(4,r2)
    mov.l   @r8+, r0
    mov.l   r0, @(8,r2)
    mov.l   @r8+, r0
    mov.l   r0, @(12,r2)
    mov.l   @r8+, r0
    mov.l   r0, @(16,r2)
    mov.l   @r8+, r0
    mov.l   r0, @(20,r2)
    mov.l   @r8+, r0
    mov.l   r0, @(24,r2)
    mov.l   @r8+, r0
    mov.l   r0, @(28,r2)
    pref    @r2
    add     #32, r2
    dt      r3
    bf/s    sq_l
    and     r6, r2
sq_pushed:
    CALL    cyc_now
    sub     r12, r0
    mov     r0, r4
    CALL    res_put
    li      r1, TCNT0
    mov.l   @r1, r13
sq_w:
    li      r1, ISTNRM
    mov.l   @r1, r0
    and     r10, r0
    cmp/eq  r10, r0
    bt      sq_got
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r13, r1
    sub     r0, r1
    li      r2, DMA_TMO
    cmp/hs  r2, r1
    bf      sq_w
    bra     sq_put
    mov     #-1, r4
sq_got:
    CALL    cyc_now
    sub     r12, r0
    mov     r0, r4
sq_put:
    CALL    res_put
    li      r1, ISTNRM
    mov.l   r10, @r1
    LEAVE
    .pool

! do_render(r4 = the value written to STARTRENDER, r5 = mode: bit 0 reset
! the core (SOFTRESET 2, then 0) after a timeout, bit 1 add the snapshot):
! clear ISTNRM bits 0-2, write STARTRENDER, poll until ISTNRM bits 0, 1 and 2
! (render done: video, ISP, TSP) have all been seen -> results: cycles to each (or -1 after 100 ms),
! ISTERR; the snapshot adds ISTNRM after the clear, just after the write and
! at the end (before ISTERR is cleared), then the registers in dr_regs
do_render:
    ENTER
    li      r1, dr_mode
    mov.l   r5, @r1
    mov     r4, r8
    li      r1, ISTNRM
    mov     #7, r0
    mov.l   r0, @r1
    mov.l   @r1, r0
    li      r1, dr_snap
    mov.l   r0, @r1
    mov     #-1, r9
    mov     #-1, r10
    mov     #-1, r11
    CALL    cyc_now
    mov     r0, r12
    li      r1, PVR + 0x14
    mov.l   r8, @r1             ! STARTRENDER
    li      r1, ISTNRM
    mov.l   @r1, r0
    li      r1, dr_snap
    mov.l   r0, @(4,r1)
    li      r1, TCNT0
    mov.l   @r1, r13
dr_l:
    li      r1, ISTNRM
    mov.l   @r1, r14
    mov     r9, r0
    cmp/eq  #-1, r0
    bf      dr_1
    mov     r14, r0
    tst     #1, r0
    bt      dr_1
    CALL    cyc_now
    sub     r12, r0
    mov     r0, r9
dr_1:
    mov     r10, r0
    cmp/eq  #-1, r0
    bf      dr_2
    mov     r14, r0
    tst     #2, r0
    bt      dr_2
    CALL    cyc_now
    sub     r12, r0
    mov     r0, r10
dr_2:
    mov     r11, r0
    cmp/eq  #-1, r0
    bf      dr_3
    mov     r14, r0
    tst     #4, r0
    bt      dr_3
    CALL    cyc_now
    sub     r12, r0
    mov     r0, r11
dr_3:                           ! all three seen?
    mov     r9, r0
    cmp/eq  #-1, r0
    bt      dr_t
    mov     r10, r0
    cmp/eq  #-1, r0
    bt      dr_t
    mov     r11, r0
    cmp/eq  #-1, r0
    bf      dr_out
dr_t:
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r13, r1
    sub     r0, r1
    li      r2, 1250000         ! 100 ms
    cmp/hs  r2, r1
    bf      dr_l
dr_out:
    li      r1, ISTNRM
    mov.l   @r1, r0
    li      r1, dr_snap
    mov.l   r0, @(8,r1)
    mov     r9, r4
    CALL    res_put
    mov     r10, r4
    CALL    res_put
    mov     r11, r4
    CALL    res_put
    li      r1, ISTERR
    mov.l   @r1, r4
    mov.l   r4, @r1
    CALL    res_put
    li      r1, dr_mode
    mov.l   @r1, r0
    tst     #2, r0
    bt      dr_nosnap
    li      r8, dr_snap
    mov     #3, r9
dr_s1:
    mov.l   @r8+, r4
    CALL    res_put
    dt      r9
    bf      dr_s1
    li      r8, dr_regs
dr_s2:
    mov.l   @r8+, r1
    tst     r1, r1
    bt      dr_nosnap
    mov.l   @r1, r4
    CALL    res_put
    bra     dr_s2
    nop
dr_nosnap:
    li      r1, dr_mode
    mov.l   @r1, r0
    tst     #1, r0
    bt      dr_noreset
    mov     r11, r0
    cmp/eq  #-1, r0
    bf      dr_noreset
    li      r1, PVR + 0x08
    mov     #2, r0
    mov.l   r0, @r1             ! SOFTRESET: core
    mov     #0, r0
    mov.l   r0, @r1
dr_noreset:
    li      r1, ISTNRM
    mov     #7, r0
    mov.l   r0, @r1
    LEAVE
    .pool

! do_hash(r4 = op arguments: address, pitch, row bytes, rows, hash index):
! 4 x 4 blocks, FNV-1a 32 over each block's bytes (row by row) -> 16
! results; then compared with exp_hashes[index]; the first wrong block's
! bytes go to the dump area (header word index << 16 | block << 8) while
! the budget lasts
do_hash:
    ENTER
    mov.l   @r4+, r8            ! address
    mov.l   @r4+, r9            ! pitch
    mov.l   @r4+, r10           ! row bytes
    mov.l   @r4+, r11           ! rows
    mov.l   @r4+, r12           ! index
    shlr2   r10                 ! block row bytes
    shlr2   r11                 ! block rows
    mov     #0, r13
dh_b:
    mov     r13, r4
    CALL    blk_base            ! r0 = block address
    mov     r0, r4
    mov     r11, r5
    li      r6, 0x811C9DC5
    li      r7, 0x01000193
dh_row:
    mov     r4, r2
    mov     r10, r3
    shlr2   r3
dh_w:
    mov.l   @r2+, r14
    extu.b  r14, r0
    xor     r0, r6
    mul.l   r7, r6
    sts     macl, r6
    shlr8   r14
    extu.b  r14, r0
    xor     r0, r6
    mul.l   r7, r6
    sts     macl, r6
    shlr8   r14
    extu.b  r14, r0
    xor     r0, r6
    mul.l   r7, r6
    sts     macl, r6
    shlr8   r14
    xor     r14, r6
    mul.l   r7, r6
    dt      r3
    bf/s    dh_w
    sts     macl, r6
    dt      r5
    bf/s    dh_row
    add     r9, r4
    li      r1, hbuf
    mov     r13, r0
    shll2   r0
    mov.l   r6, @(r0,r1)
    mov     r6, r4
    CALL    res_put
    add     #1, r13
    mov     r13, r0
    cmp/eq  #16, r0
    bf      dh_b
    ! compare with the baked hashes
    li      r1, exp_hashes
    mov     r12, r0
    shll2   r0
    shll2   r0
    shll2   r0
    add     r0, r1
    li      r2, hbuf
    mov     #0, r13
dh_c:
    mov.l   @r1+, r0
    mov.l   @r2+, r3
    cmp/eq  r0, r3
    bf      dh_mis
    add     #1, r13
    mov     r13, r0
    cmp/eq  #16, r0
    bf      dh_c
    li      r0, FULL_DUMP
    tst     r0, r0
    bt      dh_out
    bra     dh_all
    nop
dh_mis:
    li      r1, INFO2
    mov.l   @(48,r1), r0
    add     #1, r0
    mov.l   r0, @(48,r1)
    li      r0, FULL_DUMP
    tst     r0, r0
    bt      dh_dump
dh_all:
    mov     #0, r13
dh_dump:
    mov     r10, r0
    mul.l   r11, r0
    sts     macl, r5            ! block bytes
    li      r1, dump_ptr
    mov.l   @r1, r14
    li      r2, DUMP_BUF + DUMP_BUDGET
    mov     r14, r3
    add     r5, r3
    add     #4, r3
    cmp/hi  r2, r3
    bt      dh_out
    mov     r12, r0
    shll16  r0
    mov     r13, r3
    shll8   r3
    or      r3, r0
    mov.l   r0, @r14
    add     #4, r14
dh_dnext:
    mov     r13, r4
    CALL    blk_base
    mov     r0, r4
    mov     r11, r5
dh_dr:
    mov     r4, r2
    mov     r10, r3
    shlr2   r3
dh_dw:
    mov.l   @r2+, r0
    mov.l   r0, @r14
    dt      r3
    bf/s    dh_dw
    add     #4, r14
    dt      r5
    bf/s    dh_dr
    add     r9, r4
    li      r1, dump_ptr
    mov.l   r14, @r1
    li      r0, DEBUG_DUMP | FULL_DUMP  ! the following blocks too
    tst     r0, r0
    bt      dh_out
    add     #1, r13
    mov     r13, r0
    cmp/eq  #16, r0
    bt      dh_out
    mov     r10, r0
    mul.l   r11, r0
    sts     macl, r5
    mov     r14, r3
    add     r5, r3
    add     #4, r3
    li      r2, DUMP_BUF + DUMP_BUDGET
    cmp/hi  r2, r3
    bt      dh_out
    mov     r12, r0
    shll16  r0
    mov     r13, r3
    shll8   r3
    or      r3, r0
    mov.l   r0, @r14
    bra     dh_dnext
    add     #4, r14
dh_out:
    LEAVE
    .pool

! blk_base(r4 = block 0..15) -> r0 = address (uses do_hash's r8-r11).  r0-r1.
blk_base:
    mov     r4, r0
    shlr2   r0
    mul.l   r11, r0
    sts     macl, r0
    mul.l   r9, r0
    sts     macl, r1
    mov     r4, r0
    and     #3, r0
    mul.l   r10, r0
    sts     macl, r0
    add     r1, r0
    rts
    add     r8, r0

! ============================================================================
! AICA access through the G2 bus (as probe5.s)
! ============================================================================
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

! run_list(r4 = list): (op << 24 | address, value); 0 register write,
! 1 sound RAM write, 4 wait ms (address field), 0x7F end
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
    cmp/eq  #4, r0
    bt      rl_t
    cmp/eq  #0x7F, r0
    bt      rl_out
    trapa   #0x21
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
rl_t:
    mov     r9, r4
    CALL    wait_ms
    bra     rl_loop
    nop
rl_out:
    LEAVE
    .pool

! arm_reset(r4 = 1 hold, 0 run): bit 0 of 0x2C00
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

! g2dma(r4 = direction 0 to AICA, r5 = system address (physical), r6 = G2
! address, r7 = length) -> r0 = cycles or -1 (as probe5.s)
g2dma:
    ENTER
    li      r13, G2DMA
    mov     #0, r0
    mov.l   r0, @(20,r13)       ! EN = 0
    li      r1, ISTNRM
    li      r0, 0x8000
    mov.l   r0, @r1
    mov.l   r6, @r13            ! STAG
    mov.l   r5, @(4,r13)        ! STAR
    li      r0, 0x80000000
    or      r7, r0
    mov.l   r0, @(8,r13)        ! LEN (bit 31: stop at the end)
    mov.l   r4, @(12,r13)       ! DIR
    mov     #0, r0
    mov.l   r0, @(16,r13)       ! TSEL: CPU start
    mov     #1, r0
    mov.l   r0, @(20,r13)       ! EN
    CALL    cyc_now
    mov     r0, r14
    mov     #1, r0
    mov.l   r0, @(24,r13)       ! ST
    li      r1, TCNT0
    mov.l   @r1, r10
gd_l:
    li      r1, ISTNRM
    mov.l   @r1, r0
    li      r2, 0x8000
    tst     r2, r0
    bf      gd_got
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r10, r1
    sub     r0, r1
    li      r2, DMA_TMO
    cmp/hs  r2, r1
    bf      gd_l
    mov     #0, r0
    mov.l   r0, @(20,r13)       ! EN = 0 (abandon)
    bra     gd_out
    mov     #-1, r14
gd_got:
    CALL    cyc_now
    sub     r14, r0
    mov     r0, r14
    li      r1, ISTNRM
    li      r0, 0x8000
    mov.l   r0, @r1
gd_out:
    mov     r14, r0
    LEAVE
    .pool

! ============================================================================
! arm_test(r4 = ARM program | SH-4 load << 8 | window ms << 16, r5 = gap,
! r6 = 8 parameter words, r7 = results): the ARM7 runs its loop (and FIQs)
! while the SH-4 is idle, writes or reads sound RAM (a busy loop of r5
! iterations between accesses) or runs G2 DMA to it.  Results: ARM loop
! iterations and FIQs in the window, the last L register the handler read,
! the CPSR at reset, the alive word, SH-4 accesses, window cycles, SCIPD.
! ============================================================================
arm_test:
    ENTER
    mov     r4, r8
    mov     r5, r9
    mov     r6, r10
    li      r1, at_res
    mov.l   r7, @r1
    mov     #1, r4
    CALL    arm_reset
    li      r4, 0x289C          ! SCIEB = 0, SCIRE = everything
    mov     #0, r5
    CALL    aica_w
    li      r4, 0x28A4
    li      r5, 0x7FF
    CALL    aica_w
    li      r1, arm_tab
    extu.b  r8, r0
    shll2   r0
    shll    r0
    add     r0, r1
    mov.l   @r1, r12
    mov.l   @(4,r1), r13
    mov     #0, r14
at_ld:
    cmp/hs  r13, r12
    bt      at_ldd
    mov     r14, r4
    mov.l   @r12+, r5
    CALL    aram_w
    bra     at_ld
    add     #4, r14
at_ldd:
    mov     #0, r14
at_par:
    li      r4, 0x100
    add     r14, r4
    mov     r10, r1
    add     r14, r1
    mov.l   @r1, r5
    CALL    aram_w
    add     #4, r14
    mov     r14, r0
    cmp/eq  #32, r0             ! parameters 0x100-0x11F, outputs 0x120-0x157 cleared
    bf      at_par
at_z:
    li      r4, 0x100
    add     r14, r4
    mov     #0, r5
    CALL    aram_w
    add     #4, r14
    mov     r14, r0
    cmp/eq  #0x58, r0
    bf      at_z
at_go:
    CALL    g2_wait
    mov     #0, r4
    CALL    arm_reset
    mov     #2, r4
    CALL    wait_ms
    li      r4, 0x140
    CALL    aram_r
    mov     r0, r12             ! progress at the start
    li      r4, 0x144
    CALL    aram_r
    mov     r0, r13             ! FIQs at the start
    CALL    cyc_now
    li      r1, at_t0
    mov.l   r0, @r1
    mov     r8, r0
    shlr16  r0
    li      r1, TICKS_MS
    mul.l   r1, r0
    sts     macl, r11           ! window in TMU ticks
    li      r1, TCNT0
    mov.l   @r1, r10            ! (the parameter pointer is no longer needed)
    mov     #0, r14             ! SH-4 accesses
    mov     r8, r0
    shlr8   r0
    and     #255, r0
    cmp/eq  #1, r0
    bt      at_wr
    cmp/eq  #2, r0
    bt      at_rd
    cmp/eq  #3, r0
    bt      at_dma
at_idle:
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r10, r1
    sub     r0, r1
    cmp/hs  r11, r1
    bf      at_idle
    bra     at_end
    nop
at_wr:
    li      r4, ARAM + 0x10000
    mov     r14, r0
    shll2   r0
    li      r1, 0xFFC
    and     r1, r0
    add     r0, r4
    mov.l   r14, @r4
    mov     r9, r0
    tst     r0, r0
    bt      at_wr2
at_wg:
    dt      r0
    bf      at_wg
at_wr2:
    add     #1, r14
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r10, r1
    sub     r0, r1
    cmp/hs  r11, r1
    bf      at_wr
    bra     at_end
    nop
at_rd:
    li      r4, ARAM + 0x10000
    mov     r14, r0
    shll2   r0
    li      r1, 0xFFC
    and     r1, r0
    add     r0, r4
    mov.l   @r4, r0
    mov     r9, r0
    tst     r0, r0
    bt      at_rd2
at_rg:
    dt      r0
    bf      at_rg
at_rd2:
    add     #1, r14
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r10, r1
    sub     r0, r1
    cmp/hs  r11, r1
    bf      at_rd
    bra     at_end
    nop
at_dma:
    mov     #0, r4
    li      r5, ZERO_BUF & 0x1FFFFFFF
    li      r6, 0x00810000
    li      r7, 0x10000
    CALL    g2dma
    add     #1, r14
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r10, r1
    sub     r0, r1
    cmp/hs  r11, r1
    bf      at_dma
at_end:
    CALL    cyc_now
    li      r1, at_t0
    mov.l   @r1, r2
    sub     r2, r0
    mov     r0, r11             ! window cycles
    li      r4, 0x140
    CALL    aram_r
    sub     r12, r0
    mov     r0, r12
    li      r4, 0x144
    CALL    aram_r
    sub     r13, r0
    mov     r0, r13
    li      r1, at_res
    mov.l   @r1, r10
    mov.l   r12, @r10
    mov.l   r13, @(4,r10)
    li      r4, 0x148
    CALL    aram_r
    mov.l   r0, @(8,r10)
    li      r4, 0x14C
    CALL    aram_r
    mov.l   r0, @(12,r10)
    li      r4, 0x150
    CALL    aram_r
    mov.l   r0, @(16,r10)
    mov.l   r14, @(20,r10)
    mov.l   r11, @(24,r10)
    li      r4, 0x28A0
    CALL    aica_r
    mov.l   r0, @(28,r10)
    mov     #1, r4
    CALL    arm_reset
    li      r4, 0x289C
    mov     #0, r5
    CALL    aica_w
    li      r4, 0x28A4
    li      r5, 0x7FF
    CALL    aica_w
    LEAVE
    .pool

! ============================================================================
! ch2_ta(r4 = variant, r5 = TA list, r6 = bytes, r7 = results): the list to
! the TA by CH2 DMA (0: disc 4's register order; 1: SB_LMMODE0/1 = 0 first,
! CHCR2 written last; 2: as 1 from an uncached copy) or (3) by plain 32-bit
! stores to the TA FIFO.  Results: cycles to the opaque end-of-list bit
! (or -1), to the DMA end bit 19 (or -1), to the TA bit (again), then
! DMATCR2, CHCR2, DMAOR, SB_C2DSTAT, SB_C2DLEN, SB_C2DST, ISTNRM, ISTERR,
! SB_LMMODE0 as read after the wait.  The TA was set up by the case.
! ============================================================================
ch2_ta:
    ENTER
    mov     r4, r8
    mov     r5, r9
    mov     r6, r10
    mov     r7, r11
    mov     r8, r0
    cmp/eq  #2, r0
    bf      c2_nocopy
    li      r4, CH2_P2BUF
    mov     r9, r5
    mov     r10, r6
    shlr2   r6
    CALL    copy_words
    li      r9, CH2_P2BUF
c2_nocopy:
    li      r1, ISTNRM
    li      r0, 0x80080
    mov.l   r0, @r1
    mov     r8, r0
    cmp/eq  #3, r0
    bt      c2_plain
    li      r1, CHCR2
    mov     #0, r0
    mov.l   r0, @r1
    li      r1, DMAOR
    mov.l   @r1, r0             ! (read: the flags clear on the write after it)
    mov     r8, r0
    tst     r0, r0
    bt      c2_v0
    li      r1, SB_LMMODE0
    mov     #0, r0
    mov.l   r0, @r1
    mov.l   r0, @(4,r1)
    li      r1, DMAOR
    li      r0, 0x8201
    mov.l   r0, @r1
    li      r1, SAR2
    li      r0, 0x1FFFFFFF
    and     r9, r0
    mov.l   r0, @r1
    li      r1, DMATCR2
    mov     r10, r0
    shlr2   r0
    shlr2   r0
    shlr    r0
    mov.l   r0, @r1
    li      r1, SB_C2DSTAT
    li      r0, 0x10000000
    mov.l   r0, @r1
    mov.l   r10, @(4,r1)
    li      r1, CHCR2
    li      r0, 0x12C1
    mov.l   r0, @r1
    bra     c2_go
    nop
c2_v0:
    li      r1, DMAOR
    li      r0, 0x8201
    mov.l   r0, @r1
    li      r1, SAR2
    li      r0, 0x1FFFFFFF
    and     r9, r0
    mov.l   r0, @r1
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
    li      r0, 0x10000000
    mov.l   r0, @r1
    mov.l   r10, @(4,r1)
c2_go:
    CALL    cyc_now
    mov     r0, r12
    li      r1, SB_C2DSTAT
    mov     #1, r0
    bra     c2_wait
    mov.l   r0, @(8,r1)         ! SB_C2DST = 1
c2_plain:
    CALL    cyc_now
    mov     r0, r12
    mov     r9, r1
    mov     r10, r3
    shlr2   r3
    li      r2, 0xB0000000
c2_pl:
    mov.l   @r1+, r0
    mov.l   r0, @r2
    dt      r3
    bf/s    c2_pl
    add     #4, r2
c2_wait:
    mov     #-1, r13            ! DMA end
    mov     #-1, r14            ! TA end
    li      r1, TCNT0
    mov.l   @r1, r0
    li      r1, c2_t0
    mov.l   r0, @r1
c2_l:
    li      r1, ISTNRM
    mov.l   @r1, r3
    mov     r13, r0
    cmp/eq  #-1, r0
    bf      c2_a
    li      r0, 0x80000
    tst     r0, r3
    bt      c2_a
    CALL    cyc_now
    sub     r12, r0
    mov     r0, r13
c2_a:
    mov     r14, r0
    cmp/eq  #-1, r0
    bf      c2_b
    mov     r3, r0
    tst     #0x80, r0
    bt      c2_b
    CALL    cyc_now
    sub     r12, r0
    mov     r0, r14
c2_b:
    mov     r14, r0
    cmp/eq  #-1, r0
    bt      c2_tmo
    mov     r8, r0
    cmp/eq  #3, r0
    bt      c2_out
    mov     r13, r0
    cmp/eq  #-1, r0
    bf      c2_out
c2_tmo:
    li      r1, TCNT0
    mov.l   @r1, r0
    li      r1, c2_t0
    mov.l   @r1, r1
    sub     r0, r1
    li      r2, DMA_TMO
    cmp/hs  r2, r1
    bf      c2_l
c2_out:
    mov.l   r14, @r11
    mov.l   r13, @(4,r11)
    mov.l   r14, @(8,r11)
    li      r1, DMATCR2
    mov.l   @r1, r0
    mov.l   r0, @(12,r11)
    li      r1, CHCR2
    mov.l   @r1, r0
    mov.l   r0, @(16,r11)
    li      r1, DMAOR
    mov.l   @r1, r0
    mov.l   r0, @(20,r11)
    li      r1, SB_C2DSTAT
    mov.l   @r1, r0
    mov.l   r0, @(24,r11)
    mov.l   @(4,r1), r0
    mov.l   r0, @(28,r11)
    mov.l   @(8,r1), r0
    mov.l   r0, @(32,r11)
    li      r1, ISTNRM
    mov.l   @r1, r0
    mov.l   r0, @(36,r11)
    li      r1, ISTERR
    mov.l   @r1, r0
    mov.l   r0, @(40,r11)
    mov.l   r0, @r1
    li      r1, SB_LMMODE0
    mov.l   @r1, r0
    mov.l   r0, @(44,r11)
    li      r1, CHCR2
    mov     #0, r0
    mov.l   r0, @r1
    li      r1, ISTNRM
    li      r0, 0x80080
    mov.l   r0, @r1
    LEAVE
    .pool

! ============================================================================
! Progress screen
! ============================================================================
progress_init:
    ENTER
    CALL    clear_fb
    li      r4, str_title
    mov     #3, r5
    mov     #8, r6
    li      r7, C_WHITE
    CALL    draw_str
    li      r4, str_wait
    mov     #3, r5
    mov     #10, r6
    li      r7, C_YELLOW
    CALL    draw_str
    li      r4, str_wait2
    mov     #3, r5
    mov     #11, r6
    li      r7, C_YELLOW
    CALL    draw_str
    li      r4, 18              ! bar frame
    li      r5, 298
    li      r6, 604
    mov     #28, r7
    li      r3, C_GREY
    CALL    qr_rect
    li      r4, 20
    li      r5, 300
    li      r6, 600
    mov     #24, r7
    mov     #0, r3
    CALL    qr_rect
    LEAVE
    .pool

! progress_draw(r4 = cases done)
progress_draw:
    ENTER
    li      r0, 600
    mul.l   r0, r4
    sts     macl, r4
    mov     #0, r5
    li      r6, NCASES
    CALL    udiv64_r           ! r0 = 600 * done / NCASES
    tst     r0, r0
    bt      pd_out
    mov     r0, r6
    li      r4, 20
    li      r5, 300
    mov     #24, r7
    li      r3, C_GREEN
    CALL    qr_rect
pd_out:
    LEAVE
    .pool

! udiv64_r(r4 = value, r6 = divisor) -> r0 = value / divisor (32-bit)
udiv64_r:
    mov     r4, r5
    mov     #0, r4
    li      r0, udiv64
    jmp     @r0
    nop
    .pool

! ============================================================================
! Results: payload, compression, pages
! ============================================================================
build_payload:
    ENTER
    li      r8, RAW_BUF
    li      r0, 0x53523944      ! "D9RS"
    mov.l   r0, @r8
    li      r0, VERSION
    mov.l   r0, @(4,r8)
    li      r0, NCASES
    mov.l   r0, @(8,r8)
    li      r1, res_ptr
    mov.l   @r1, r9
    li      r0, RES_BASE
    sub     r0, r9              ! result bytes
    mov     r9, r0
    shlr2   r0
    mov.l   r0, @(12,r8)
    li      r1, dump_ptr
    mov.l   @r1, r10
    li      r0, DUMP_BUF
    sub     r0, r10             ! dump bytes
    mov.l   r10, @(16,r8)
    li      r1, vid_info
    mov.l   @r1, r0
    mov.l   @(4,r1), r2
    shll8   r2
    or      r2, r0
    li      r1, pmc_ok
    mov.l   @r1, r2
    shll16  r2
    or      r2, r0
    mov.l   r0, @(20,r8)
    li      r1, CCR
    mov.l   @r1, r0
    mov.l   r0, @(24,r8)
    li      r1, t_start
    mov.l   @r1, r2
    li      r1, TCNT0
    mov.l   @r1, r0
    sub     r0, r2
    mov.l   r2, @(28,r8)        ! TMU0 ticks for all the cases
    li      r4, RAW_BUF + 32
    li      r5, RES_BASE
    mov     r9, r6
    shlr2   r6
    CALL    copy_words
    li      r4, RAW_BUF + 32
    add     r9, r4
    li      r5, DUMP_BUF
    mov     r10, r6
    shlr2   r6
    CALL    copy_words
    mov     #32, r0
    add     r9, r0
    add     r10, r0
    li      r1, INFO2
    li      r2, RAW_BUF
    mov.l   r2, @(24,r1)
    mov.l   r0, @(28,r1)
    mov.l   r10, @(44,r1)
    LEAVE
    .pool

! make_pages: LZ_BUF = raw length, FNV-1a 32 of the raw bytes, LZSS
! tokens; split into pages of PDATA bytes, each with its header, encoded
! into MATS
make_pages:
    ENTER
    li      r1, INFO2
    mov.l   @(28,r1), r9        ! raw length
    li      r8, LZ_BUF
    mov.l   r9, @r8
    li      r4, RAW_BUF
    mov     r9, r5
    li      r6, 0x811C9DC5
    CALL    fnv
    mov.l   r0, @(4,r8)
    li      r4, RAW_BUF
    mov     r9, r5
    li      r6, LZ_BUF + 8
    CALL    lz_compress
    add     #8, r0
    mov     r0, r10             ! compressed length
    li      r1, INFO2
    mov.l   r8, @(32,r1)
    mov.l   r10, @(36,r1)
    ! pages = ceil(length / PDATA)
    mov     r10, r4
    li      r0, PDATA - 1
    add     r0, r4
    li      r6, PDATA
    CALL    udiv64_r
    mov     r0, r11             ! pages
    li      r1, INFO2
    mov.l   r11, @(40,r1)
    li      r1, npages
    mov.l   r11, @r1
    mov     #0, r12             ! page
mp_l:
    li      r13, PAGES
    mov     r12, r0
    shll8   r0
    shll2   r0
    add     r0, r13             ! page bytes
    li      r0, PDATA
    mul.l   r12, r0
    sts     macl, r14           ! offset
    mov     r10, r5
    sub     r14, r5
    li      r0, PDATA
    cmp/hi  r0, r5
    bf      mp_len
    mov     r0, r5
mp_len:
    mov     #0x44, r0           ! 'D'
    mov.b   r0, @r13
    mov     #0x39, r0           ! '9'
    mov.b   r0, @(1,r13)
    mov     #FORMAT, r0
    mov.b   r0, @(2,r13)
    mov     #0x52, r0           ! 'R' results
    mov.b   r0, @(3,r13)
    mov     r12, r0
    mov.b   r0, @(4,r13)
    mov     r11, r0
    mov.b   r0, @(5,r13)
    mov     r5, r0
    mov.b   r0, @(6,r13)
    shlr8   r0
    mov.b   r0, @(7,r13)
    mov.l   r5, @-r15
    ! data
    mov     r13, r4
    add     #PHDR, r4
    li      r1, LZ_BUF
    add     r14, r1
    mov     r5, r6
mp_cp:
    mov.b   @r1+, r0
    mov.b   r0, @r4
    dt      r6
    bf/s    mp_cp
    add     #1, r4
    mov     r13, r4
    add     #PHDR, r4
    mov.l   @r15, r5
    li      r6, 0x811C9DC5
    CALL    fnv
    mov.b   r0, @(8,r13)
    shlr8   r0
    mov.b   r0, @(9,r13)
    shlr8   r0
    mov.b   r0, @(10,r13)
    shlr8   r0
    mov.b   r0, @(11,r13)
    mov.l   @r15+, r5
    add     #PHDR, r5
    mov     r13, r4
    CALL    qr_encode
    li      r5, qr_mat          ! keep the matrix
    li      r4, MATS
    li      r0, QR_MAT_SZ
    mul.l   r12, r0
    sts     macl, r0
    add     r0, r4
    li      r6, QR_MAT_SZ
mp_m:
    mov.b   @r5+, r0
    mov.b   r0, @r4
    dt      r6
    bf/s    mp_m
    add     #1, r4
    add     #1, r12
    cmp/hs  r11, r12
    bf      mp_l
    LEAVE
    .pool

! lz_compress(r4 = src, r5 = n, r6 = dst) -> r0 = bytes written.  LZSS:
! a flag byte before each 8 items (bit i, LSB first: 1 = match); a literal
! is one byte; a match two: (offset - 1) >> 4, ((offset - 1) & 15) << 4 |
! (length - 3); offsets 1..LZ_WIN, lengths 3..18.
lz_compress:
    ENTER
    mov     r4, r8              ! src
    mov     r5, r9              ! n
    mov     r6, r10             ! out
    mov.l   r6, @-r15
    mov     #0, r11             ! i
lz_group:
    cmp/hs  r9, r11
    bt      lz_done
    mov     r10, r12            ! flag byte
    add     #1, r10
    mov     #0, r13             ! flags
    mov     #0, r14             ! bit
lz_item:
    cmp/hs  r9, r11
    bt      lz_flush
    mov     r9, r1
    sub     r11, r1             ! n - i
    mov     #18, r0
    cmp/hi  r0, r1
    bf      lz_ml
    mov     r0, r1              ! r1 = maxlen
lz_ml:
    mov     #0, r2              ! best length
    mov     #0, r3              ! best offset
    mov     r8, r5
    add     r11, r5             ! p_i
    mov     #3, r0
    cmp/hs  r0, r1
    bf      lz_emit
    li      r0, LZ_WIN
    mov     r5, r4
    sub     r0, r4              ! p_j start
    cmp/hs  r8, r4
    bt      lz_j
    mov     r8, r4
    mov     r11, r0             ! (i < LZ_WIN: from src)
    tst     r0, r0
    bt      lz_emit
lz_j:
    cmp/hs  r5, r4
    bt      lz_emit
    mov.b   @r4, r0
    mov.b   @r5, r7
    cmp/eq  r0, r7
    bf      lz_jn
    mov     #1, r6
lz_l:
    cmp/hs  r1, r6
    bt      lz_le
    mov     r4, r0
    add     r6, r0
    mov.b   @r0, r0
    mov     r5, r7
    add     r6, r7
    mov.b   @r7, r7
    cmp/eq  r0, r7
    bf      lz_le
    bra     lz_l
    add     #1, r6
lz_le:
    cmp/hi  r2, r6
    bf      lz_jn
    mov     r6, r2
    mov     r5, r3
    sub     r4, r3
    cmp/hs  r1, r2
    bt      lz_emit
lz_jn:
    bra     lz_j
    add     #1, r4
lz_emit:
    mov     #3, r0
    cmp/hs  r0, r2
    bt      lz_match
    mov.b   @r5, r0             ! literal
    mov.b   r0, @r10
    add     #1, r10
    bra     lz_next
    add     #1, r11
lz_match:
    add     #-1, r3
    mov     r3, r0
    shlr2   r0
    shlr2   r0
    mov.b   r0, @r10
    mov     r3, r0
    and     #15, r0
    shll2   r0
    shll2   r0
    mov     r2, r6
    add     #-3, r6
    or      r6, r0
    mov.b   r0, @(1,r10)
    add     #2, r10
    add     r2, r11
    mov     #1, r0
    shld    r14, r0
    or      r0, r13
lz_next:
    add     #1, r14
    mov     r14, r0
    cmp/eq  #8, r0
    bf      lz_item
lz_flush:
    mov     r13, r0
    bra     lz_group
    mov.b   r0, @r12
lz_done:
    mov.l   @r15+, r0
    sub     r0, r10
    mov     r10, r0
    LEAVE
    .pool

! ============================================================================
! The QR loop: every page, PAGE_FIELDS fields each, forever (AUTO: once,
! then INFO+60 = 1 and the loop goes on)
! ============================================================================
show_loop:
    ENTER
    CALL    clear_fb
    li      r4, str_film1
    mov     #47, r5
    mov     #2, r6
    li      r7, C_YELLOW
    CALL    draw_str
    li      r4, str_film2
    mov     #47, r5
    mov     #3, r6
    li      r7, C_YELLOW
    CALL    draw_str
    li      r4, str_film3
    mov     #47, r5
    mov     #4, r6
    li      r7, C_YELLOW
    CALL    draw_str
    li      r4, str_d6
    mov     #0, r5
    mov     #2, r6
    li      r7, C_WHITE
    CALL    draw_str
sl_round:
    mov     #0, r8
sl_p:
    li      r1, npages
    mov.l   @r1, r0
    cmp/hs  r0, r8
    bt      sl_end
    li      r5, MATS            ! the page's matrix into qr_mat
    li      r0, QR_MAT_SZ
    mul.l   r8, r0
    sts     macl, r0
    add     r0, r5
    li      r4, qr_mat
    li      r6, QR_MAT_SZ
sl_m:
    mov.b   @r5+, r0
    mov.b   r0, @r4
    dt      r6
    bf/s    sl_m
    add     #1, r4
    CALL    wait_vbl
    li      r4, QR_X
    li      r5, QR_Y
    mov     #QR_SCALE, r6
    CALL    qr_draw
    mov     r8, r4
    CALL    page_label
    li      r1, INFO            ! for emulator runs: this screen's page
    mov.l   @(28,r1), r0
    add     #1, r0
    mov.l   r0, @(28,r1)
    mov     r8, r0
    shll    r0
    mov.l   r0, @(56,r1)
    li      r2, PAGES
    mov     r8, r0
    shll8   r0
    shll2   r0
    add     r0, r2
    add     #64, r1         ! r1 = INFO2
    mov.l   r2, @(0,r1)
    mov.b   @(6,r2), r0
    extu.b  r0, r3
    mov.b   @(7,r2), r0
    extu.b  r0, r0
    shll8   r0
    or      r3, r0
    add     #PHDR, r0
    mov.l   r0, @(4,r1)
    li      r0, QR_SIZE
    mov.l   r0, @(12,r1)
    li      r0, qr_mat
    mov.l   r0, @(16,r1)
    li      r9, PAGE_FIELDS
    li      r0, AUTO
    tst     r0, r0
    bt      sl_h
    li      r9, AUTO_HOLD
sl_h:
    CALL    wait_vbl
    dt      r9
    bf      sl_h
    bra     sl_p
    add     #1, r8
sl_end:
    li      r1, INFO
    mov     #1, r0
    bra     sl_round
    mov.l   r0, @(60,r1)
    .pool

! page_label(r4 = page): "PAGE" / "nn/NN" in the left margin
page_label:
    ENTER
    mov     r4, r8
    li      r4, str_page
    mov     #0, r5
    mov     #5, r6
    li      r7, C_WHITE
    CALL    draw_str
    add     #1, r8
    mov     r8, r4
    mov     #2, r5
    mov     #0, r6
    li      r7, lblbuf
    CALL    fmt_udec
    mov     #47, r1             ! '/'
    mov.b   r1, @r0
    add     #1, r0
    mov     r0, r7
    li      r1, npages
    mov.l   @r1, r4
    mov     #2, r5
    mov     #0, r6
    CALL    fmt_udec
    mov     #0, r1
    mov.b   r1, @r0
    li      r4, lblbuf
    mov     #0, r5
    mov     #6, r6
    li      r7, C_YELLOW
    CALL    draw_str
    LEAVE
    .pool

! ============================================================================
! Exception hook (diag.s): the saved registers, the stage and where, the
! case and op as a QR code ("D6" page, kind 'X'), alternating with the
! diag screen every 4 s
! ============================================================================
crash_show:
    li      r8, PAGES
    mov     #0x44, r0
    mov.b   r0, @r8
    mov     #0x39, r0
    mov.b   r0, @(1,r8)
    mov     #FORMAT, r0
    mov.b   r0, @(2,r8)
    mov     #0x58, r0           ! 'X'
    mov.b   r0, @(3,r8)
    mov     #0, r0
    mov.b   r0, @(4,r8)
    mov     #1, r0
    mov.b   r0, @(5,r8)
    mov     #88, r0             ! data bytes
    mov.b   r0, @(6,r8)
    mov     #0, r0
    mov.b   r0, @(7,r8)
    mov     r8, r4
    add     #PHDR, r4
    li      r5, DIAG_SAVE
    mov     #16, r6
    CALL    copy_words          ! 64 bytes: vector, EXPEVT, INTEVT, TEA, SPC, SSR, PR, R15, R8-R14, (pad)
    li      r5, diag_info
    mov     #4, r6
    CALL    copy_words          ! stage, where a, where b, fb
    li      r1, cur_case
    mov.l   @r1, r0
    mov.l   r0, @r4
    li      r1, cur_op
    mov.l   @r1, r0
    mov.l   r0, @(4,r4)
    li      r1, res_ptr
    mov.l   @r1, r0
    mov.l   r0, @(8,r4)
    mov.l   r15, @(12,r4)       ! (pad, the handler's stack)
    mov     r8, r4
    add     #PHDR, r4
    mov     #88, r5
    li      r6, 0x811C9DC5
    CALL    fnv
    mov.b   r0, @(8,r8)
    shlr8   r0
    mov.b   r0, @(9,r8)
    shlr8   r0
    mov.b   r0, @(10,r8)
    shlr8   r0
    mov.b   r0, @(11,r8)
    mov     r8, r4
    li      r5, PHDR + 88
    CALL    qr_encode
cs_loop:
    CALL    clear_fb
    li      r4, QR_X
    li      r5, QR_Y
    mov     #QR_SCALE, r6
    CALL    qr_draw
    li      r4, str_crash
    mov     #0, r5
    mov     #5, r6
    li      r7, C_RED
    CALL    draw_str
    li      r9, CRASH_HOLD
cs_h1:
    CALL    wait_vbl
    dt      r9
    bf      cs_h1
    CALL    diag_screen
    li      r9, CRASH_HOLD
cs_h2:
    CALL    wait_vbl
    dt      r9
    bf      cs_h2
    bra     cs_loop
    nop
    .pool

! ============================================================================
! Data
! ============================================================================
    .align 4
res_ptr:    .long 0
dump_ptr:   .long 0
cur_case:   .long 0
cur_op:     .long 0
pmc_ok:     .long 0
t_start:    .long 0
npages:     .long 0
at_res:     .long 0
at_t0:      .long 0
c2_t0:      .long 0
dr_mode:    .long 0
dr_snap:    .long 0, 0, 0
dr_regs:                        ! do_render's snapshot (see probe7_gen.py SNAP_NAMES)
    .long PVR + 0x014, PVR + 0x020, PVR + 0x02C, PVR + 0x048, PVR + 0x04C, PVR + 0x060
    .long PVR + 0x068, PVR + 0x06C, PVR + 0x07C, PVR + 0x08C, PVR + 0x10C, PVR + 0x134
    .long PVR + 0x138, PVR + 0x140, PVR + 0x144, 0xA05F6904, 0
hbuf:       .space 64
lblbuf:     .space 16
str_title:  .asciz "Yuki no Hi HARDWARE PROBE DISC 9"
str_wait:   .asciz "TESTS RUNNING - UNDER A MINUTE."
str_wait2:  .asciz "FILM THE QR CODES THAT FOLLOW."
str_film1:  .asciz "FILM"
str_film2:  .asciz "EVERY"
str_film3:  .asciz "PAGE"
str_d6:     .asciz "DISC 9"
str_page:   .asciz "PAGE"
str_crash:  .asciz "CRASH"
    .align 4
    .include "probe9_data.s"
    .include "probe9_aica.s"
    .align 4
    .include "qr_tables_data.s"
    .align 4
image_end_code:
    .assert image_end_code < INFO - 0x100, "code and tables run into INFO / DIAG_SAVE"
    .space 0x8C0C0000 - image_end_code
    .include "probe9_blobs.s"
