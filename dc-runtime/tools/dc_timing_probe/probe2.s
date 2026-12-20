! ============================================================================
! Dreamcast hardware probe disc 2 (1ST_READ.BIN, entered at 0x8C010000)
!
! Original work, MIT licence (part of illbleed-recomp).  Build with
! build2.py, which also generates gen/probe2_data.s and gen/dsp_expect.s
! (probe2_gen.py, harness/dsp_expect.c).
!
! Three questions, each answered on its own page(s):
!   1. CLOCK  TMU0 (assumed Pphi/4 = 12.5 MHz) and the vblank rate against
!             the AICA RTC (32.768 kHz crystal, whole seconds): is the VGA
!             rate 60.09 Hz, or is TMU0 0.24% slow?
!   2. FPU    FIPR / FTRV / FMAC rounding (one rounding or one per step),
!             FSCA and FSRRA bit patterns.
!   3. AICA   the effect DSP (arithmetic, shifter, addressing, conversions,
!             ring buffer, MIXS, pipeline quirks), the envelope generator as
!             seen through the channel monitor, and the playback rate.
! plus a few memory / bus timing rows.
!
! Everything runs on the SH-4; the ARM7 is held in reset and MVOL is 0, so
! the console stays silent.  Each page is shown for HOLD_FIELDS as soon as
! its test finishes (so a later hang cannot lose it); at the end all pages
! repeat.  Page text is also kept in RAM (TEXT) for the emulator harnesses,
! and the raw results at RES.
!
! Entry: as probe.s (SR.BL = 1, dead VBR, caches off; see dclib/hw.s).
! ============================================================================

    .equ STACK_TOP,   0x8C0F0000
    .equ INFO,        0x8C0BFF00   ! +0 magic, +28 pages drawn, +32 version,
                                   ! +36 stage, +44 pages, +48 TEXT, +52 RES
    .equ TEXT,        0x8C0C0000   ! [page][25 rows] x 44 bytes: 40 chars, NUL, -, colour
    .equ RES,         0x8C0D0000   ! raw results (see the RES_ offsets)
    .equ RES_CLK,     RES + 0x000
    .equ RES_FPU,     RES + 0x100  ! 24 FPU results, 12 x (sin, cos), 12 FSRRA
    .equ RES_FSCA,    RES_FPU + 96
    .equ RES_FSRRA,   RES_FSCA + 96
    .equ RES_DSP,     RES + 0x300  ! one word per DSP row, then stray count, first
    .equ RES_ENV,     RES + 0x500  ! per sample: ticks, monitor A, monitor B
    .equ RES_RATE,    RES + 0x700  ! per setting: samples, ticks, rate x 100
    .equ RES_TIME,    RES + 0x800  ! per timing test: min, med ticks, min, med cyc x 100
    .equ MAGIC_RUN,   0x204E5552   ! "RUN "
    .equ MAGIC_DONE,  0x454E4F44   ! "DONE"
    .equ VERSION,     0x0200

    .equ CLOCK_SECS,  90           ! -D CLOCK_SECS=n (harness runs: shorter)
    .equ HOLD_FIELDS, 420          ! each new page is shown this long (7 s at 60 Hz)
    .equ PAGE_FIELDS, 480          ! then all pages repeat, 8 s each
    .equ CRASH_AT,    0            ! -D CRASH_AT=n: trapa at stage n
    .equ SAFE,        0

    .equ TEXT_X0,     80
    .equ TEXT_Y0,     32
    .equ ROWB,        44           ! bytes per TEXT row
    .equ NPAGES,      8
    .equ PG_CLOCK,    0
    .equ PG_FPU1,     1
    .equ PG_FPU2,     2
    .equ PG_FSCA,     3
    .equ PG_DSPA,     4
    .equ PG_DSPB,     5
    .equ PG_ENV,      6
    .equ PG_RATE,     7

    .equ CCR_A,       0x0909
    .equ NRUNS,       7
    .equ BUF_BIG,     0x8C200000

    .equ AICA_REG,    0xA0700000
    .equ ARAM,        0xA0800000
    .equ RTC_HI,      0xA0710000
    .equ RTC_LO,      0xA0710004
    .equ G2_FIFO,     0xA05F688C
    .equ MARK32,      0x5A5A5A5A
    .equ TICKS_S,     12500000     ! TMU0 ticks per second at Pphi/4 (assumed)

    .equ C_RED,       0xF800
    .equ C_ORANGE,    0xFC00

    .include "dclib/hw.s"
    .include "dclib/macros.s"

    .org 0x8C010000
start:
    DIAG_ENTRY                  ! stage 0: border blue
    li      r15, STACK_TOP
    CALL    diag_install        ! stage 1: own VBR, SR.BL = 0
    CRASHPOINT 1
    li      r0, 0x00040000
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
    CALL    diag_stage          ! stage 2: video (green)
    CRASHPOINT 2
    li      r4, CCR_A
    CALL    ccr_set + P2OFS
    mov     #3, r4
    CALL    diag_stage          ! stage 3: caches on (magenta)
    CRASHPOINT 3
    CALL    tmu_init
    mov     #4, r4
    CALL    diag_stage          ! stage 4: TMU0 (yellow)
    CRASHPOINT 4
    CALL    text_init

    ! ---- 1. clock ----
    mov     #1, r4
    mov     #0, r5
    CALL    diag_where
    CALL    clock_page_head
    mov     #5, r4
    CALL    stage_bar           ! stage 5: clock test (orange bar)
    mov     #PG_CLOCK, r4
    CALL    show_page
    CRASHPOINT 5
    CALL    clock_test
    CALL    clock_page
    mov     #PG_CLOCK, r4
    CALL    reveal

    ! ---- 2. FPU ----
    mov     #2, r4
    mov     #0, r5
    CALL    diag_where
    CALL    fpu_run
    CALL    fpu_pages
    mov     #PG_FPU1, r4
    CALL    reveal
    mov     #PG_FPU2, r4
    CALL    reveal
    mov     #PG_FSCA, r4
    CALL    reveal

    ! ---- 3. AICA ----
    mov     #6, r4
    CALL    stage_bar           ! stage 6: AICA (white bar)
    CRASHPOINT 6
    mov     #3, r4
    mov     #0, r5
    CALL    diag_where
    li      r4, aica_init_list
    CALL    run_list
    mov     #3, r4
    mov     #1, r5
    CALL    diag_where
    CALL    dsp_test
    CALL    dsp_pages
    mov     #PG_DSPA, r4
    CALL    reveal
    mov     #PG_DSPB, r4
    CALL    reveal
    mov     #4, r4
    mov     #0, r5
    CALL    diag_where
    CALL    env_test
    CALL    env_page
    mov     #PG_ENV, r4
    CALL    reveal
    mov     #5, r4
    mov     #0, r5
    CALL    diag_where
    CALL    rate_test

    ! ---- 4. timing rows ----
    mov     #7, r4
    CALL    stage_bar           ! stage 7: timing (grey bar)
    mov     #6, r4
    mov     #0, r5
    CALL    diag_where
    CALL    time_run
    CALL    rate_page
    mov     #PG_RATE, r4
    CALL    reveal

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
    CALL    stage_bar           ! stage 8: all done (black bar)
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
! Pages
! ============================================================================
! text_init: all TEXT rows empty, page titles and footers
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
    ! subtitle (row 1) from page_sub[page]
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

! row_ptr(r4 = page, r5 = row) -> r0 = TEXT row address (clobbers r1)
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

! put_row(r4 = page, r5 = row, r6 = colour, r7 = 1: checksum in columns 38-39)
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

! cksum_ns(r4 = buf, r5 = len) -> r0: h = (h * 31 + c) & 0xFF over the
! non-space characters (so spacing need not be transcribed exactly)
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

! draw_row(r4 = page, r5 = row): draw one TEXT row on the screen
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

! show_page(r4 = page)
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
    li      r1, cur_stage       ! the stage bar again (clear_fb erased it)
    mov.l   @r1, r4
    CALL    diag_stage
    LEAVE
    .pool

! stage_bar(r4 = stage): diag_stage, remembered for show_page
stage_bar:
    li      r1, cur_stage
    mov.l   r4, @r1
    li      r1, INFO
    mov.l   r4, @(36,r1)
    li      r0, diag_stage
    jmp     @r0
    nop
    .pool

! reveal(r4 = page): show it, hold HOLD_FIELDS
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

! ----------------------------------------------------------------------------
! rowf(r4 = format, r5 = args) -> linebuf (40 columns, space filled).
! Format: text, and %<w>[.<d>]<T>, each taking the next 32-bit argument:
!   D unsigned decimal, width w, d decimals    S signed (sign before digits)
!   X hex, w digits     A w characters at the address    C one character
! ----------------------------------------------------------------------------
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
    cmp/eq  #37, r0             ! '%'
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
    cmp/eq  #46, r0             ! '.'
    bf      rf_type
    mov.b   @r8+, r0
    extu.b  r0, r0
    add     #-48, r0
    mov     r0, r12
    mov.b   @r8+, r0
    extu.b  r0, r0
rf_type:
    mov.l   @r9+, r4
    cmp/eq  #88, r0             ! X
    bt      rf_hex
    cmp/eq  #65, r0             ! A
    bt      rf_str
    cmp/eq  #67, r0             ! C
    bt      rf_chr
    cmp/eq  #83, r0             ! S
    bt      rf_sgn
    mov     r11, r5             ! D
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
    mov     #43, r13            ! '+'
    cmp/pz  r4
    bt      rf_sp
    neg     r4, r4
    mov     #45, r13            ! '-'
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
    mov     #35, r0             ! no room for the sign: '#'
    mov.b   r0, @r10
    bra     rf_loop
    mov     r14, r10
rf_done:
    LEAVE
    .pool

! emit(r4 = format, r5 = page, r6 = row, r7 = colour): rowf(args), put_row
! with a checksum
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

! emit_plain: as emit, without a checksum (headers)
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

! mul64(r4 = hi, r5 = lo, r6 = m) -> r0 = hi, r1 = lo of (hi:lo) * m
mul64:
    dmulu.l r5, r6
    sts     macl, r1
    sts     mach, r2
    mul.l   r4, r6
    sts     macl, r0
    rts
    add     r2, r0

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
    li      r1, 12500
    mul.l   r1, r4
    li      r0, wait_ticks
    jmp     @r0
    sts     macl, r4
    .pool

! ============================================================================
! 1. Clock: TMU0 and vblanks across CLOCK_SECS whole AICA RTC seconds
! ============================================================================
! RES_CLK: +0 status (0 ok, 1 no RTC edge in 3 s, 2 timeout), +4 RTC high
! and +8 low at the first edge, +12 seconds, +16 edges, +20 jumps (an edge
! that moved by more than 1), +24 glitches (a changed read not confirmed),
! +28 TMU ticks, +32/+36 min/max ticks between 1-second edges, +40 vblanks,
! +44 ticks from the first to the last vblank, +48 t0, +52 last edge time,
! +56 first vblank time, +60 last vblank time, +64 end time,
! +68 ticks per RTC second x 10, +72 TMU error in ppm x 10 (signed),
! +76 vblank Hz x 10^4 by the RTC, +80 vblank Hz x 10^4 at 12.5 MHz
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
    mov.l   r0, @(32,r8)        ! min
    li      r9, TCNT0
    li      r10, RTC_LO
    li      r12, ISTNRM
    ! stable low half
ct_s0:
    mov.l   @r10, r11
    extu.w  r11, r11
    mov.l   @r10, r0
    extu.w  r0, r0
    cmp/eq  r11, r0
    bf      ct_s0
    ! wait for the first edge (3 s at most)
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
    mov     #1, r0              ! no RTC edge
    bra     ct_out
    mov.l   r0, @r8
ct_e0:
    mov     r0, r2
    mov.l   @r10, r0
    extu.w  r0, r0
    cmp/eq  r2, r0
    bf      ct_w0t
    mov.l   @r9, r1             ! t0
    mov.l   r1, @(48,r8)
    mov.l   r1, @(52,r8)
    mov     r0, r11
    mov.l   r0, @(8,r8)
    li      r1, RTC_HI
    mov.l   @r1, r1
    extu.w  r1, r1
    mov.l   r1, @(4,r8)
    mov     #8, r0
    mov.l   r0, @r12            ! vblank counting starts now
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
    mov.l   @r9, r1             ! timeout?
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
    mov.l   @(52,r8), r3
    mov.l   r1, @(52,r8)
    sub     r1, r3              ! ticks since the last edge
    mov     r0, r2
    sub     r11, r2
    extu.w  r2, r2              ! seconds moved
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
    ! derived values
    mov.l   @(48,r8), r0
    mov     r8, r1
    add     #64, r1
    mov.l   @r1, r1
    sub     r1, r0
    mov.l   r0, @(28,r8)        ! total ticks
    mov.l   @(12,r8), r6        ! seconds
    tst     r6, r6
    bt      ct_out
    mov     #10, r1
    dmulu.l r0, r1
    sts     mach, r4
    sts     macl, r5
    CALL    udiv64
    mov     r8, r9
    add     #64, r9
    mov.l   r0, @(4,r9)         ! +68 ticks per second x 10
    mov     r0, r10
    li      r1, 125000000
    mov     r10, r4
    sub     r1, r4              ! signed difference (x 10)
    mov     #0, r11
    cmp/pz  r4
    bt      ct_pp
    neg     r4, r4
    mov     #1, r11
ct_pp:
    shll    r4                  ! ppm x 10 = diff x 10 / 12.5 = diff x 2 / 25
    mov     r4, r5
    mov     #0, r4
    mov     #25, r6
    CALL    udiv64
    tst     r11, r11
    bt      ct_pp2
    neg     r0, r0
ct_pp2:
    mov.l   r0, @(8,r9)         ! +72
    mov.l   @(40,r8), r12       ! vblanks
    mov     #2, r0
    cmp/hs  r0, r12
    bf      ct_out
    add     #-1, r12            ! intervals
    mov.l   @(56,r8), r0
    mov.l   @(60,r8), r1
    sub     r1, r0
    mov.l   r0, @(44,r8)        ! span
    mov     r0, r13
    ! Hz x 10^4 by the RTC = intervals x (ticks/s x 10) x 1000 / span
    dmulu.l r12, r10
    sts     mach, r4
    sts     macl, r5
    li      r6, 1000
    CALL    mul64
    mov     r0, r4
    mov     r1, r5
    mov     r13, r6
    CALL    udiv64
    mov.l   r0, @(12,r9)        ! +76
    ! Hz x 10^4 at 12.5 MHz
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
    mov.l   r0, @(16,r9)        ! +80
ct_out:
    LEAVE
    .pool

! clock_progress(r4 = seconds so far): row 20 of the clock page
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

clock_page:
    ENTER
    li      r8, RES_CLK
    li      r9, RES_CLK + 64
    li      r10, args
    ! row 2: RTC start, seconds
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
    ! edges, jumps, glitches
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
    mov.l   @(28,r8), r0
    mov.l   r0, @r10
    li      r4, fmt_clk3
    mov     #PG_CLOCK, r5
    mov     #5, r6
    li      r7, C_WHITE
    CALL    emit
    mov.l   @(32,r8), r0
    mov.l   r0, @r10
    mov.l   @(36,r8), r0
    mov.l   r0, @(4,r10)
    li      r4, fmt_clk4
    mov     #PG_CLOCK, r5
    mov     #6, r6
    li      r7, C_WHITE
    CALL    emit
    mov.l   @(40,r8), r0
    mov.l   r0, @r10
    mov.l   @(44,r8), r0
    mov.l   r0, @(4,r10)
    li      r4, fmt_clk5
    mov     #PG_CLOCK, r5
    mov     #7, r6
    li      r7, C_WHITE
    CALL    emit
    mov.l   @(4,r9), r0
    mov.l   r0, @r10
    li      r4, fmt_clk6
    mov     #PG_CLOCK, r5
    mov     #9, r6
    li      r7, C_GREEN
    CALL    emit
    mov.l   @(8,r9), r0
    mov.l   r0, @r10
    li      r4, fmt_clk7
    mov     #PG_CLOCK, r5
    mov     #10, r6
    li      r7, C_GREEN
    CALL    emit
    mov.l   @(12,r9), r0
    mov.l   r0, @r10
    li      r4, fmt_clk8
    mov     #PG_CLOCK, r5
    mov     #11, r6
    li      r7, C_GREEN
    CALL    emit
    mov.l   @(16,r9), r0
    mov.l   r0, @r10
    li      r4, fmt_clk9
    mov     #PG_CLOCK, r5
    mov     #12, r6
    li      r7, C_GREEN
    CALL    emit
    li      r1, vid_info
    mov.l   @r1, r0
    mov.l   r0, @r10            ! cable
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
    mov     #14, r6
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
! 2. FPU
! ============================================================================
fpu_run:
    ENTER
    li      r8, fpu_cases
    li      r9, RES_FPU
    mov     #0, r10
fr_loop:
    mov.l   @(4,r8), r0
    lds     r0, fpscr
    mov     r8, r1
    add     #8, r1
    mov.l   @r8, r0
    cmp/eq  #1, r0
    bt      fr_ftrv
    cmp/eq  #2, r0
    bt      fr_fmac
    fmov.s  @r1+, fr0           ! FIPR FV0, FV4 -> FR7
    fmov.s  @r1+, fr1
    fmov.s  @r1+, fr2
    fmov.s  @r1+, fr3
    fmov.s  @r1+, fr4
    fmov.s  @r1+, fr5
    fmov.s  @r1+, fr6
    fmov.s  @r1+, fr7
    fipr    fv0, fv4
    bra     fr_next
    fmov.s  fr7, @r9
fr_ftrv:
    li      r2, fpu_mtx
    frchg
    fmov.s  @r2+, fr0
    fmov.s  @r2+, fr1
    fmov.s  @r2+, fr2
    fmov.s  @r2+, fr3
    fmov.s  @r2+, fr4
    fmov.s  @r2+, fr5
    fmov.s  @r2+, fr6
    fmov.s  @r2+, fr7
    fmov.s  @r2+, fr8
    fmov.s  @r2+, fr9
    fmov.s  @r2+, fr10
    fmov.s  @r2+, fr11
    fmov.s  @r2+, fr12
    fmov.s  @r2+, fr13
    fmov.s  @r2+, fr14
    fmov.s  @r2+, fr15
    frchg
    fmov.s  @r1+, fr0
    fmov.s  @r1+, fr1
    fmov.s  @r1+, fr2
    fmov.s  @r1+, fr3
    ftrv    xmtrx, fv0
    li      r3, ftmp + 16
    fmov.s  fr3, @-r3
    fmov.s  fr2, @-r3
    fmov.s  fr1, @-r3
    fmov.s  fr0, @-r3
    mov.l   @(24,r8), r0        ! component
    shll2   r0
    mov.l   @(r0,r3), r1
    bra     fr_next
    mov.l   r1, @r9
fr_fmac:
    fmov.s  @r1+, fr0           ! FR2 = FR0 * FR1 + FR2
    fmov.s  @r1+, fr1
    fmov.s  @r1+, fr2
    fmac    fr0, fr1, fr2
    fmov.s  fr2, @r9
fr_next:
    li      r0, 0x00040000
    lds     r0, fpscr
    add     #4, r9
    add     #64, r8
    add     #1, r10
    mov     r10, r0
    cmp/eq  #FPU_NCASES, r0
    bf      fr_loop
    ! FSCA FPUL, DR2 (round to nearest)
    li      r8, fsca_cases
    li      r9, RES_FSCA
    mov     #FSCA_N, r10
fs_loop:
    mov.l   @r8, r0
    lds     r0, fpul
    fsca    fpul, dr2
    fmov.s  fr2, @r9
    add     #4, r9
    fmov.s  fr3, @r9
    add     #4, r9
    dt      r10
    bf/s    fs_loop
    add     #12, r8
    ! FSRRA
    li      r8, fsrra_cases
    li      r9, RES_FSRRA
    mov     #FSRRA_N, r10
fq_loop:
    fmov.s  @r8, fr2
    fsrra   fr2
    fmov.s  fr2, @r9
    add     #4, r9
    dt      r10
    bf/s    fq_loop
    add     #8, r8
    LEAVE
    .pool

! fpu_rows(r4 = page, r5 = first record, r6 = count, r7 = first row)
fpu_rows:
    ENTER
    mov     r4, r12
    mov     r5, r10
    mov     r6, r11
    mov     r7, r13
fw_loop:
    mov     r10, r0
    shll2   r0
    shll2   r0
    shll2   r0                  ! x 64
    li      r8, fpu_cases
    add     r0, r8              ! record
    mov     r10, r0
    shll2   r0
    li      r1, RES_FPU
    mov.l   @(r0,r1), r9        ! result
    ! match letters
    li      r3, letters
    li      r5, hyp_names
    mov.l   @(56,r8), r6        ! valid mask
    mov     r8, r7
    add     #40, r7             ! expected[4]
    mov     #4, r2
fw_l:
    mov     #32, r0
    shlr    r6
    bf      fw_put
    mov.l   @r7, r1
    mov     #46, r0             ! '.'
    cmp/eq  r1, r9
    bf      fw_put
    mov.b   @r5, r0
fw_put:
    mov.b   r0, @r3
    add     #1, r3
    add     #1, r5
    dt      r2
    bf/s    fw_l
    add     #4, r7
    li      r1, args
    mov.l   r10, @r1            ! id
    mov     r8, r0
    add     #60, r0
    mov.l   r0, @(4,r1)         ! name
    mov.l   @(4,r8), r0
    tst     #1, r0
    li      r0, str_rn
    bt      fw_rm
    li      r0, str_rz
fw_rm:
    mov.l   r0, @(8,r1)
    mov.l   r9, @(12,r1)
    li      r0, letters
    mov.l   r0, @(16,r1)
    li      r4, fmt_fpu
    mov     r12, r5
    mov     r13, r6
    li      r7, C_WHITE
    CALL    emit
    add     #1, r10
    add     #1, r13
    dt      r11
    bf      fw_loop
    LEAVE
    .pool

! signed difference of two bit patterns -> r0 (clamped to +-99: '%3S' has
! room for the sign)
bitdiff:
    sub     r5, r4
    mov     r4, r0
    li      r1, 99
    cmp/gt  r1, r0
    bt      bd_hi
    neg     r1, r1
    cmp/ge  r1, r0
    bt      bd_out
    rts
    mov     r1, r0
bd_hi:
    mov     r1, r0
bd_out:
    rts
    nop
    .pool

fpu_pages:
    ENTER
    ! page FPU1: FIPR (records 0-9), FMAC (18-23)
    mov     #PG_FPU1, r4
    mov     #0, r5
    mov     #10, r6
    mov     #2, r7
    CALL    fpu_rows
    mov     #PG_FPU1, r4
    mov     #18, r5
    mov     #6, r6
    mov     #13, r7
    CALL    fpu_rows
    li      r4, fmt_hyp
    mov     #PG_FPU1, r5
    mov     #20, r6
    li      r7, C_GREY
    CALL    emit_plain
    li      r4, fmt_hyp2
    mov     #PG_FPU1, r5
    mov     #21, r6
    li      r7, C_GREY
    CALL    emit_plain
    ! page FPU2: FTRV (10-17), FSRRA
    mov     #PG_FPU2, r4
    mov     #10, r5
    mov     #8, r6
    mov     #2, r7
    CALL    fpu_rows
    li      r4, fmt_rra_h
    mov     #PG_FPU2, r5
    mov     #10, r6
    li      r7, C_CYAN
    CALL    emit_plain
    mov     #0, r10
fp_rra:
    mov     r10, r0
    shll2   r0
    shll    r0
    li      r1, fsrra_cases
    add     r0, r1
    mov.l   @r1, r8             ! input
    mov.l   @(4,r1), r11        ! exact
    mov     r10, r0
    shll2   r0
    li      r1, RES_FSRRA
    mov.l   @(r0,r1), r9
    mov     r9, r4
    mov     r11, r5
    CALL    bitdiff
    li      r1, args
    mov.l   r8, @r1
    mov.l   r9, @(4,r1)
    mov.l   r0, @(8,r1)
    li      r4, fmt_rra
    mov     #PG_FPU2, r5
    mov     r10, r6
    add     #11, r6
    li      r7, C_WHITE
    CALL    emit
    add     #1, r10
    mov     r10, r0
    cmp/eq  #FSRRA_N, r0
    bf      fp_rra
    ! page FSCA
    mov     #0, r10
fp_sca:
    mov     r10, r0
    mov     r0, r1
    shll    r0
    add     r1, r0
    shll2   r0                  ! x 12
    li      r1, fsca_cases
    add     r0, r1
    mov     r1, r11
    mov     r10, r0
    shll2   r0
    shll    r0
    li      r1, RES_FSCA
    add     r0, r1
    mov.l   @r1, r12            ! sin
    mov.l   @(4,r1), r13        ! cos
    mov     r12, r4
    mov.l   @(4,r11), r5
    CALL    bitdiff
    mov     r0, r8
    mov     r13, r4
    mov.l   @(8,r11), r5
    CALL    bitdiff
    li      r1, args
    mov.l   @r11, r2
    mov.l   r2, @r1
    mov.l   r12, @(4,r1)
    mov.l   r8, @(8,r1)
    mov.l   r13, @(12,r1)
    mov.l   r0, @(16,r1)
    li      r4, fmt_sca
    mov     #PG_FSCA, r5
    mov     r10, r6
    add     #2, r6
    li      r7, C_WHITE
    CALL    emit
    add     #1, r10
    mov     r10, r0
    cmp/eq  #FSCA_N, r0
    bf      fp_sca
    li      r4, fmt_sca_n
    mov     #PG_FSCA, r5
    mov     #16, r6
    li      r7, C_GREY
    CALL    emit_plain
    LEAVE
    .pool

! ============================================================================
! 3. AICA (SH-4 side, through the G2 bus)
! ============================================================================
! g2_wait: until the G2 FIFO is empty (bounded, like KallistiOS g2_fifo_wait)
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

! run_list(r4 = command list from probe2_gen.py): (op << 24 | address, value)
!   0 register write, 1 sound RAM write, 2/3 fill with zero/marker, 4 wait ms,
!   5 scan for words other than the marker (dsp_stray, dsp_stray_first),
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

! ---- DSP ----
dsp_test:
    ENTER
    li      r1, dsp_stray
    mov     #0, r0
    mov.l   r0, @r1
    mov.l   r0, @(4,r1)
    li      r4, dsp_main_list
    CALL    run_list
    mov     #3, r4
    mov     #2, r5
    CALL    diag_where
    li      r4, dsp_quirk_list
    CALL    run_list
    mov     #3, r4
    mov     #3, r5
    CALL    diag_where
    ! read the result rows
    li      r8, dsp_rows
    li      r9, RES_DSP
    mov     #DSP_NROWS, r10
dt_loop:
    mov.l   @r8, r11
    mov     r11, r0
    shlr16  r0
    shlr8   r0
    mov     r0, r12             ! kind
    li      r1, 0x00FFFFFF
    and     r1, r11
    tst     r12, r12
    bf      dt_reg
    mov     r11, r4
    mov     #-4, r1
    and     r1, r4
    CALL    aram_r
    mov     r0, r2
    mov     r11, r0
    tst     #2, r0
    bt      dt_lo
    shlr16  r2
dt_lo:
    bra     dt_store
    extu.w  r2, r2
dt_reg:
    mov     r12, r0
    cmp/eq  #1, r0
    bf      dt_mixs
    mov     r11, r4
    CALL    aica_r
    bra     dt_store
    mov     r0, r2
dt_mixs:
    mov     r11, r4
    add     #4, r4
    CALL    aica_r
    shll2   r0
    shll2   r0
    mov     r0, r13
    mov     r11, r4
    CALL    aica_r
    and     #15, r0
    or      r13, r0
    mov     r0, r2
dt_store:
    mov.l   r2, @r9
    add     #4, r9
    add     #16, r8
    dt      r10
    bf      dt_loop
    li      r1, dsp_stray
    mov.l   @r1, r0
    mov.l   r0, @r9
    mov.l   @(4,r1), r0
    mov.l   r0, @(4,r9)
    li      r4, dsp_end_list
    CALL    run_list
    LEAVE
    .pool

dsp_pages:
    ENTER
    mov     #0, r10             ! row index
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
    mov     #PG_DSPA, r5
    mov     r10, r6
    add     #2, r6
    mov     #22, r1
    cmp/hs  r1, r10
    bf      dp_pg
    mov     #PG_DSPB, r5
    add     #-22, r6
dp_pg:
    li      r4, fmt_dsp
    li      r7, C_WHITE
    CALL    emit
    add     #1, r10
    mov     r10, r0
    cmp/eq  #DSP_NROWS, r0
    bf      dp_loop
    ! stray writes outside the expected words
    li      r1, args
    li      r2, RES_DSP + DSP_NROWS * 4
    mov.l   @r2, r0
    mov.l   r0, @r1
    mov.l   @(4,r2), r0
    mov.l   r0, @(4,r1)
    li      r4, fmt_stray
    mov     #PG_DSPB, r5
    mov     #DSP_NROWS - 22 + 2, r6
    li      r7, C_WHITE
    CALL    emit
    LEAVE
    .pool

! ---- envelope: two channels keyed on together, monitor every ENV_INTERVAL ----
env_test:
    ENTER
    li      r4, env_setup_list
    CALL    run_list
    li      r4, env_on_list
    CALL    run_list
    li      r1, TCNT0
    mov.l   @r1, r12            ! t0 (just after key on)
    li      r9, RES_ENV
    mov     #0, r10             ! sample index
    mov     #0, r11             ! target ticks
et_loop:
    li      r1, TCNT0
et_w:
    mov.l   @r1, r0
    mov     r12, r2
    sub     r0, r2
    cmp/hs  r11, r2
    bf      et_w
    mov     r10, r0
    cmp/eq  #ENV_KEYOFF, r0
    bf      et_s
    li      r4, env_off_list
    CALL    run_list
et_s:
    li      r4, 0x280C
    li      r5, ENV_CH_A << 8
    CALL    aica_w
    li      r1, TCNT0
    mov.l   @r1, r13
    li      r4, 0x2810
    CALL    aica_r
    mov.l   r0, @(4,r9)
    li      r4, 0x280C
    li      r5, ENV_CH_B << 8
    CALL    aica_w
    li      r4, 0x2810
    CALL    aica_r
    mov.l   r0, @(8,r9)
    mov     r12, r0
    sub     r13, r0
    mov.l   r0, @r9             ! ticks since key on
    add     #12, r9
    li      r0, ENV_INTERVAL_TK
    add     r0, r11
    add     #1, r10
    mov     r10, r0
    cmp/eq  #ENV_N, r0
    bf      et_loop
    LEAVE
    .pool

env_page:
    ENTER
    li      r8, RES_ENV
    mov     #0, r10
ep_loop:
    li      r11, args
    mov.l   @r8, r4             ! ms = ticks / 12500
    mov     #0, r0
    mov     r4, r5
    mov     #0, r4
    li      r6, 12500
    CALL    udiv64
    mov.l   r0, @r11
    mov.l   @(4,r8), r0
    mov.l   r0, @(4,r11)
    li      r1, 0x1FFF
    and     r1, r0
    mov.l   r0, @(8,r11)
    mov.l   @(4,r8), r0
    shlr8   r0
    shlr2   r0
    shlr    r0
    shlr2   r0
    and     #3, r0
    li      r1, str_phase
    mov.b   @(r0,r1), r0
    mov.l   r0, @(12,r11)
    mov.l   @(8,r8), r0
    mov.l   r0, @(16,r11)
    li      r1, 0x1FFF
    and     r1, r0
    mov.l   r0, @(20,r11)
    mov.l   @(8,r8), r0
    shlr8   r0
    shlr2   r0
    shlr    r0
    shlr2   r0
    and     #3, r0
    li      r1, str_phase
    mov.b   @(r0,r1), r0
    mov.l   r0, @(24,r11)
    li      r4, fmt_env
    mov     #PG_ENV, r5
    mov     r10, r6
    add     #2, r6
    li      r7, C_WHITE
    CALL    emit
    add     #12, r8
    add     #1, r10
    mov     r10, r0
    cmp/eq  #ENV_N, r0
    bf      ep_loop
    LEAVE
    .pool

! ---- playback rate: CA advance over a TMU0 interval ----
rate_test:
    ENTER
    li      r4, rate_setup_list
    CALL    run_list
    li      r4, 0x280C
    li      r5, RATE_CH << 8
    CALL    aica_w
    li      r8, rate_cases
    li      r9, RES_RATE
    mov     #RATE_N, r10
rt_loop:
    li      r4, RATE_CH * 0x80 + 0x18
    mov.l   @(4,r8), r5
    CALL    aica_w
    li      r4, RATE_CH * 0x80
    li      r5, RATE_W0 | 0xC000    ! KYONB + KYONEX
    CALL    aica_w
    mov     #20, r4
    CALL    wait_ms
    li      r4, 0x2814
    CALL    aica_r
    mov     r0, r11             ! CA0
    li      r1, TCNT0
    mov.l   @r1, r12            ! t0
    mov.l   @(8,r8), r13        ! ticks to wait
rt_w:
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r12, r2
    sub     r0, r2
    cmp/hs  r13, r2
    bf      rt_w
    li      r4, 0x2814
    CALL    aica_r
    mov     r0, r2
    li      r1, TCNT0
    mov.l   @r1, r1
    sub     r11, r2
    extu.w  r2, r2              ! samples
    mov     r12, r3
    sub     r1, r3              ! ticks
    mov.l   r2, @r9
    mov.l   r3, @(4,r9)
    ! rate x 100 = samples x 1.25e9 / ticks
    li      r1, 1250000000
    dmulu.l r2, r1
    sts     mach, r4
    sts     macl, r5
    mov     r3, r6
    CALL    udiv64
    mov.l   r0, @(8,r9)
    li      r4, RATE_CH * 0x80
    li      r5, RATE_W0 | 0x8000    ! key off
    CALL    aica_w
    mov     #30, r4
    CALL    wait_ms
    add     #12, r9
    add     #16, r8
    dt      r10
    bf      rt_loop
    LEAVE
    .pool

rate_page:
    ENTER
    li      r8, rate_cases
    li      r9, RES_RATE
    mov     #0, r10
rp_loop:
    li      r1, args
    mov.l   @r8, r0
    mov.l   r0, @r1             ! OCT (signed)
    mov.l   @(4,r8), r0
    li      r2, 0x3FF
    and     r2, r0
    mov.l   r0, @(4,r1)
    mov.l   @r9, r0
    mov.l   r0, @(8,r1)
    mov.l   @(4,r9), r0
    mov.l   r0, @(12,r1)
    mov.l   @(8,r9), r0
    mov.l   r0, @(16,r1)
    li      r4, fmt_rate
    mov     #PG_RATE, r5
    mov     r10, r6
    add     #2, r6
    li      r7, C_WHITE
    CALL    emit
    add     #16, r8
    add     #12, r9
    add     #1, r10
    mov     r10, r0
    cmp/eq  #RATE_N, r0
    bf      rp_loop
    ! AICA sample clock against TMU0 (setting 0, nominal 44100.00 Hz), ppm x 10
    li      r1, RES_RATE
    mov.l   @(8,r1), r4
    li      r1, 4410000
    sub     r1, r4
    mov     #0, r11
    cmp/pz  r4
    bt      rp_pos
    neg     r4, r4
    mov     #1, r11
rp_pos:
    li      r1, 1000
    mul.l   r1, r4
    sts     macl, r5
    mov     #0, r4
    li      r6, 441
    CALL    udiv64
    tst     r11, r11
    bt      rp_s
    neg     r0, r0
rp_s:
    li      r1, args
    mov.l   r0, @r1
    li      r4, fmt_aclk
    mov     #PG_RATE, r5
    mov     #RATE_N + 2, r6
    li      r7, C_GREEN
    CALL    emit
    ! timing rows
    li      r4, fmt_time_h
    mov     #PG_RATE, r5
    mov     #RATE_N + 4, r6
    li      r7, C_CYAN
    CALL    emit_plain
    mov     #0, r10
rp_t:
    mov     r10, r4
    CALL    time_row
    mov     r10, r6
    add     #RATE_N + 5, r6
    li      r4, fmt_time
    mov     #PG_RATE, r5
    li      r7, C_WHITE
    CALL    emit
    add     #1, r10
    mov     r10, r0
    cmp/eq  #NTESTS, r0
    bf      rp_t
    LEAVE
    .pool

! ============================================================================
! 4. Timing rows (the probe's method: min and median of NRUNS, CCR 0x0909)
! ============================================================================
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

time_run:
    ENTER
    mov     #0, r10
tr_test:
    mov     #6, r4
    mov     r10, r5
    CALL    diag_where
    mov     r10, r0
    mov     r0, r1
    add     r0, r0
    add     r1, r0
    shll2   r0
    shll    r0                  ! x 24
    li      r11, tests
    add     r0, r11
    mov.l   @(4,r11), r12       ! N
    li      r4, CCR_A
    CALL    ccr_set + P2OFS
    add     #-NRUNS*4, r15
    mov     #0, r13
tr_run:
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
    bf      tr_run
    mov     r15, r4
    mov     #NRUNS, r5
    CALL    sort_u32
    mov     r10, r0
    shll2   r0
    shll2   r0
    li      r14, RES_TIME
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
    bf      tr_test
    LEAVE
    .pool

! time_row(r4 = test): args for fmt_time
time_row:
    ENTER
    mov     r4, r8
    mov     r8, r0
    mov     r0, r1
    add     r0, r0
    add     r1, r0
    shll2   r0
    shll    r0
    li      r9, tests
    add     r0, r9              ! descriptor
    mov     r8, r0
    shll2   r0
    shll2   r0
    li      r10, RES_TIME
    add     r0, r10
    li      r11, args
    mov.l   r8, @r11
    mov     r9, r0
    add     #16, r0
    mov.l   r0, @(4,r11)
    mov.l   @(8,r10), r0
    mov.l   r0, @(8,r11)
    mov.l   @(12,r10), r0
    mov.l   r0, @(12,r11)
    mov.l   @(8,r9), r12        ! insn x 10
    mov.l   r12, @(16,r11)
    mov     #0, r0
    mov.l   r0, @(20,r11)
    tst     r12, r12
    bt      trw_out
    mov.l   @(8,r10), r1
    mov     #10, r2
    dmulu.l r1, r2
    sts     mach, r4
    sts     macl, r5
    mov     r12, r6
    cmp/hs  r6, r4
    bt      trw_out
    CALL    udiv64
    mov.l   r0, @(20,r11)
trw_out:
    LEAVE
    .pool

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

! kernels: r4 = N
    .align 32
k_empty:
k_empty_L:
    dt      r4
    bf      k_empty_L
k_empty_E:
    rts
    nop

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

k_g2fifo:
    li      r8, G2_FIFO
    .align 32
k_g2fifo_L:
    .rept 8
    mov.l   @r8, r0
    .endr
    dt      r4
    bf      k_g2fifo_L
k_g2fifo_E:
    rts
    nop
    .pool

k_aicard:
    li      r8, AICA_REG + 0x2800
    .align 32
k_aicard_L:
    .rept 8
    mov.l   @r8, r0
    .endr
    dt      r4
    bf      k_aicard_L
k_aicard_E:
    rts
    nop
    .pool

k_aramrd:
    li      r1, ARAM + 0x030000
    .align 32
k_aramrd_L:
    .rept 8
    mov.l   @r1+, r0
    .endr
    dt      r4
    bf      k_aramrd_L
k_aramrd_E:
    rts
    nop
    .pool

k_rtcrd:
    li      r8, RTC_LO
    .align 32
k_rtcrd_L:
    .rept 8
    mov.l   @r8, r0
    .endr
    dt      r4
    bf      k_rtcrd_L
k_rtcrd_E:
    rts
    nop
    .pool

.macro TESTL nm, fn, iters
    .long   \fn, \iters, (\fn_E - \fn_L) * 5, 0
    .ascii  \nm
.endm
    .align 4
tests:
    TESTL   "EMPTY   ", k_empty,    1048576
    TESTL   "LDP2    ", k_ldp2,     65536
    TESTL   "VRAM32  ", k_vr32,     262144
    TESTL   "VR32LD  ", k_vr32ld,   32768
    TESTL   "TMUREAD ", k_tmurd,    65536
    TESTL   "HOLLYRD ", k_hollyrd,  65536
    TESTL   "G2FIFO  ", k_g2fifo,   16384
    TESTL   "AICARD  ", k_aicard,   4096
    TESTL   "ARAMRD  ", k_aramrd,   4096
    TESTL   "RTCRD   ", k_rtcrd,    4096
tests_end:
    .equ NTESTS, (tests_end - tests) // 24

! ============================================================================
! Data
! ============================================================================
    .align 4
args:       .space 32
ftmp:       .space 16
dsp_stray:  .long 0, 0
cur_page:   .long 0
cur_stage:  .long 5
letters:    .space 4
hyp_names:  .ascii "ESPF"
str_rn:     .ascii "RN"
str_rz:     .ascii "RZ"
str_phase:  .ascii "A12R"
mode_names: .ascii "VGA NTSCPAL "
    .align 4
page_sub:
    .long sub_clock, sub_fpu1, sub_fpu2, sub_fsca, sub_dsp, sub_dsp, sub_env, sub_rate

fmt_title:  .asciz "ILLBLEED HW PROBE 2  V2.000  PAGE %1D/%1D"
fmt_foot:   .asciz "PHOTOGRAPH EVERY PAGE (CK = ROW CHECK)"
fmt_blank:  .asciz " "
sub_clock:  .asciz "CLOCK: TMU0 + VBLANK VS AICA RTC"
sub_fpu1:   .asciz "ID OP   RM RESULT   ESPF (FIPR, FMAC)"
sub_fpu2:   .asciz "ID OP   RM RESULT   ESPF (FTRV)"
sub_fsca:   .asciz "FSCA ANGLE  SIN      ULP  COS      ULP"
sub_dsp:    .asciz "ID NAME         VALUE OURS"
sub_env:    .asciz "  MS  CH8 EG8  P  CH9 EG9  P"
sub_rate:   .asciz "OC FNS SAMPLS    TICKS  RATE-HZ"
fmt_progress: .asciz "MEASURING %3D OF %3D S ..."
fmt_clk_wait: .asciz "(WAIT FOR THE RESULTS, ABOUT 1.5 MIN)"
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
fmt_fpu:    .asciz "%2D %4A %2A %8X %4A"
fmt_hyp:    .asciz "E EXACT SUM, ONE ROUNDING  S STEPWISE"
fmt_hyp2:   .asciz "P PAIRWISE  F ROUNDED PRODUCTS, EXACT SUM"
fmt_rra_h:  .asciz "FSRRA INPUT RESULT   ULP"
fmt_rra:    .asciz "RRA %8X %8X %3S"
fmt_sca:    .asciz "%5X %8X %3S %8X %3S"
fmt_sca_n:  .asciz "ULP = RESULT - CORRECTLY ROUNDED"
fmt_dsp:    .asciz "%2D %12A %5X %5X %1C"
fmt_stray:  .asciz "STRAY WRITES %6D FIRST %6X"
fmt_env:    .asciz "%4D %4X %4D %1C %4X %4D %1C"
fmt_rate:   .asciz "%2S %3X %6D %9D %9.2D"
fmt_aclk:   .asciz "AICA 44.1K VS TMU %7.1S PPM"
fmt_time_h: .asciz "ID NAME    MIN-CYC MED-CYC INSN   CPI"
fmt_time:   .asciz "%2D %7A %7.2D %7.2D %4.1D %5.2D"

    .align 4
    .include "probe2_data.s"
    .include "dsp_expect.s"

    .assert end_of_program <= INFO, "program overlaps INFO"
    .assert NTESTS <= 11, "timing rows fit the page"
    .assert DSP_NROWS - 22 + 3 <= 24, "DSP rows fit two pages"
end_of_program:
