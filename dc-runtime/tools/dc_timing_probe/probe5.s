! ============================================================================
! Dreamcast hardware probe disc 5 (1ST_READ.BIN, entered at 0x8C010000)
!
! Original work, MIT licence (part of illbleed-recomp).  Build with
! build5.py, which runs probe5_gen.py (QR tables, AICA lists, test tones, the
! ARM7 program).  The QR encoder (dclib/qr.s) follows Project Nayuki's QR
! Code generator (MIT); see THIRD_PARTY_NOTICES.md.
!
! Questions (results/probe5_expected.txt says what our runtime gives):
!   1. SETUP   cable, CCR, performance counter, vblank rate, and which Maple
!              devices answer DEVINFO on A, A1, A2, B, C, D.
!   2. SOUND   how long clearing the 2 MB of sound RAM takes: the shape of
!              the Katana SDK's sdSndMemClear (syG2Write: 32-bit stores
!              from a C loop, the G2 and AICA FIFO polled every 8 stores,
!              ARM7 held), tight 32-bit / 16-bit store loops with FIFO waits
!              every 8 or every store, G2 DMA in 64 KB chunks, no FIFO wait;
!              and with the ARM7 running (spinning, or a load/store loop
!              whose iterations are counted).
!   3. MAPLE   Maple DMA latency, started right after vblank-in as the
!              game's kdVbInHandler does: the game's own frame (GETCOND to
!              port A, DEVINFO to B, C, D), each port alone, the sub-units
!              A1 / A2, and (only if A1 holds a memory card) the read-only
!              GETMINFO and BREAD of block 255.  Nothing is ever written to
!              a memory card or sent to a Jump Pack except DEVINFO.
!   4. SUMMARY page checksums.  5. FILTER (optional): plays test tones
!              through the AICA filter settings the game uses, for an
!              audio capture; only when X is pressed on that page.
!
! Output: every page as text (rows with a 2-digit checksum, as discs 2-4)
! and as a QR code of the same text (Y switches), A / B next / previous
! page.  Without a controller on port A the screens cycle on their own.
!
! Entry: as probe4.s (SR.BL = 1, dead VBR, caches off; see dclib/hw.s).
! Interrupts stay masked; every exception shows the diag exception screen.
! ============================================================================

    .equ STACK_TOP,   0x8C0F0000
    .equ INFO,        0x8C0BFF00   ! +0 magic, +28 screens drawn, +32 version,
                                   ! +36 stage, +44 pages, +48 TEXT, +52 RES,
                                   ! +56 screen (page * 2 + view), +60 auto pass
                                   ! done, +64 QR payload, +68 its length,
                                   ! +72 QR cut, +76 QR size, +80 QR matrix
    .equ TEXT,        0x8C0C0000
    .equ RES,         0x8C0D0000
    .equ RES_SND,     RES          ! per sound test 32 bytes: cycles, result char,
                                   ! ARM count, bytes, wrong markers
    .equ RES_MPL,     RES + 0x400  ! per Maple test 64 bytes (see mpl_test)
    .equ RES_DEV,     RES + 0x800  ! per scanned unit 32 bytes: word 0, function, name
    .equ RES_PCK,     RES + 0xA00  ! page checksums
    .equ RES_MISC,    RES + 0xB00  ! +0 TMU ticks / 120 vblanks, +4 cycles, +8 ARM idle
                                   ! count / 100 ms, +12 flags (bit 0 pad, bit 1 VMU)
    .equ MAGIC_RUN,   0x204E5552
    .equ MAGIC_DONE,  0x454E4F44
    .equ VERSION,     0x0500

    .equ HOLD_FIELDS, 240          ! each new page as its test finishes: 4 s
    .equ AUTO_FIELDS, 480          ! no controller: 8 s per screen
    .equ AUTO,        0            ! -D AUTO=1: emulator run, every screen once
    .equ AUTO_HOLD,   20           !   for AUTO_HOLD fields, then INFO+60 = 1
    .equ AUTO_FILTER, 0            ! -D AUTO_FILTER=1: AUTO also plays the tones
    .equ NREP,        32           ! Maple: DMAs per test
    .equ CRASH_AT,    0
    .equ SAFE,        0

    .equ TEXT_X0,     80
    .equ TEXT_Y0,     32
    .equ ROWB,        44
    .equ NPAGES,      6
    .equ PG_SETUP,    0
    .equ PG_SND,      1
    .equ PG_MPL1,     2
    .equ PG_MPL2,     3
    .equ PG_SUM,      4
    .equ PG_FILT,     5
    .equ NSND,        11
    .equ NMPL,        10

    .equ CCR_A,       0x0909
    .equ TICKS_MS,    12500
    .equ PMCR1,       0xFF000084
    .equ PMCTR1H,     0xFF100004
    .equ PMCTR1L,     0xFF100008
    .equ FPSCR_STD,   0x00040000
    .equ AICA_REG,    0xA0700000
    .equ ARAM,        0xA0800000
    .equ G2_FIFO,     0xA05F688C
    .equ MARK32,      0x5A5A5A5A
    .equ SPG_STATUS,  0xA05F810C
    .equ MAPLE_REG,   0xA05F6C00
    .equ MAPLE_TX,    0xAC200000   ! command table (P2)
    .equ MAPLE_RX,    0xAC204000   ! receive buffers, 0x400 per frame (P2)
    .equ ZERO_BUF,    0xAC300000   ! 64 KB of zeros for the G2 DMA clear (P2)
    .equ QR_X,        16
    .equ QR_Y,        52
    .equ QR_SCALE,    4

    .equ C_RED,       0xF800
    .equ C_ORANGE,    0xFC00

    .include "dclib/hw.s"
    .include "dclib/macros.s"
    .include "qr_tables.s"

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
    mov.l   r0, @(56,r1)
    mov.l   r0, @(60,r1)
    li      r0, VERSION
    mov.l   r0, @(32,r1)
    mov     #NPAGES, r0
    mov.l   r0, @(44,r1)
    li      r0, TEXT
    mov.l   r0, @(48,r1)
    li      r0, RES
    mov.l   r0, @(52,r1)
    add     #64, r1
    li      r0, qr_payload
    mov.l   r0, @r1
    li      r0, QR_SIZE
    mov.l   r0, @(12,r1)
    li      r0, qr_mat
    mov.l   r0, @(16,r1)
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
    CALL    res_clear
    CALL    text_init
    mov     #5, r4
    CALL    stage_bar
    mov     #PG_SETUP, r4
    CALL    show_page

    ! ---- AICA: ARM7 held, silent ----
    mov     #1, r4
    mov     #0, r5
    CALL    diag_where
    li      r4, aica_init_list
    CALL    run_list

    ! ---- 1. setup: vblank rate, Maple devices ----
    mov     #1, r4
    mov     #1, r5
    CALL    diag_where
    CALL    maple_init
    CALL    setup_test
    CALL    setup_page
    mov     #PG_SETUP, r4
    CALL    reveal

    ! ---- 2. sound RAM clear ----
    mov     #6, r4
    CALL    stage_bar
    CALL    snd_section
    mov     #PG_SND, r4
    CALL    reveal

    ! ---- 3. Maple timing ----
    mov     #7, r4
    CALL    stage_bar
    CALL    mpl_section
    mov     #PG_MPL1, r4
    CALL    reveal
    mov     #PG_MPL2, r4
    CALL    reveal
    CALL    snd_last
    mov     #PG_SND, r4
    CALL    reveal

    ! ---- 4. summary, then the viewer ----
    CALL    filt_page
    CALL    sum_page
    li      r1, INFO
    li      r0, MAGIC_DONE
    mov.l   r0, @r1
all_done:                       ! (emulator runs put a breakpoint here)
    nop
    mov     #8, r4
    CALL    stage_bar
    CALL    viewer
    bra     all_done
    nop
    .pool

    .include "dclib/sys.s"
    .include "dclib/video.s"
    .include "dclib/text.s"
    .include "dclib/diag.s"
    .include "dclib/qr.s"

! ============================================================================
! Timing helpers (as probe4.s)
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

! ratio(r4 = v, r5 = m, r6 = d) -> r0 = v * m / d (0xFFFFFFFF if it does not
! fit, d = 0 or v = 0xFFFFFFFF; shown as ####)
ratio:
    sts.l   pr, @-r15
    mov     r4, r0
    cmp/eq  #-1, r0
    bt      ra_ovf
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

! us_of(r4 = cycles or -1) -> r0 = microseconds at 199.49 MHz (or -1)
us_of:
    mov     #100, r5
    li      r6, 19949
    li      r0, ratio
    jmp     @r0
    nop
    .pool

! sort_u32(r4 = array, r5 = n): ascending (insertion sort)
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

res_clear:
    li      r1, RES
    li      r2, 0x1000 / 4
    mov     #0, r0
rc_l:
    mov.l   r0, @r1
    dt      r2
    bf/s    rc_l
    add     #4, r1
    rts
    nop
    .pool

! ============================================================================
! Pages (as probe4.s): NPAGES x 25 rows of ROWB bytes in TEXT (40 chars, NUL,
! pad, colour).  Rows 0 (title), 1 (subtitle), 2 (column header, optional)
! and 24 (footer) are fixed.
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
    li      r1, page_hdr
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

! show_page(r4 = page): the text view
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
    mov     r8, r0
    shll    r0
    add     #1, r0
    mov.l   r0, @(56,r1)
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

! reveal(r4 = page): text view, held HOLD_FIELDS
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

! emit_now(r4 = format, r5 = page, r6 = row, r7 = colour): emit, and draw the
! row at once if that page is on screen
emit_now:
    ENTER
    mov     r5, r8
    mov     r6, r9
    CALL    emit
    li      r1, cur_page
    mov.l   @r1, r0
    cmp/eq  r8, r0
    bf      en_out
    mov     r8, r4
    mov     r9, r5
    CALL    draw_row
en_out:
    LEAVE
    .pool

! ============================================================================
! AICA access through the G2 bus (as probe4.s)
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

! run_list(r4 = list from probe5_gen.py): (op << 24 | address, value)
!   0 register write, 1 sound RAM write, 4 wait ms (address field),
!   0x20 tone status row (value = tone index), 0x7F end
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
    cmp/eq  #0x20, r0
    bt      rl_n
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
rl_t:
    mov     r9, r4
    CALL    wait_ms
    bra     rl_loop
    nop
rl_n:
    mov     r10, r4
    CALL    tone_status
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

! arm_load(r4 = mode): ARM held, program at sound RAM 0, mode, count = 0
arm_load:
    ENTER
    mov     r4, r11
    mov     #1, r4
    CALL    arm_reset
    li      r8, arm_blob
    mov     #0, r9
    li      r10, (arm_blob_end - arm_blob) / 4
al_cp:
    mov     r9, r4
    mov.l   @r8+, r5
    CALL    aram_w
    add     #4, r9
    dt      r10
    bf      al_cp
    li      r4, ARM_PAR
    mov     r11, r5
    CALL    aram_w
    li      r4, ARM_PAR + 4
    mov     #0, r5
    CALL    aram_w
    CALL    g2_wait
    LEAVE
    .pool

! ============================================================================
! 1. Setup: vblank rate, Maple device scan
! ============================================================================
setup_test:
    ENTER
    CALL    wait_vbl
    li      r1, TCNT0
    mov.l   @r1, r8
    CALL    cyc_now
    mov     r0, r9
    li      r10, 120
st_v:
    CALL    wait_vbl
    dt      r10
    bf      st_v
    li      r1, TCNT0
    mov.l   @r1, r0
    CALL    cyc_now
    mov     r0, r2
    li      r1, TCNT0
    mov.l   @r1, r0
    sub     r0, r8
    sub     r9, r2
    li      r1, RES_MISC
    mov.l   r8, @r1
    mov.l   r2, @(4,r1)
    ! device scan: DEVINFO to A, A1, A2, B, C, D in one DMA
    li      r4, d_scan
    CALL    maple_build
    CALL    maple_run
    li      r8, RES_DEV
    li      r9, MAPLE_RX
    mov     #0, r10
st_d:
    mov.l   @r9, r0
    mov.l   r0, @r8
    mov.l   @(4,r9), r0
    mov.l   r0, @(4,r8)
    mov     r9, r1              ! product name: response bytes 4 + 18, 16 chars
    add     #22, r1
    mov     r8, r2
    add     #8, r2
    mov     #16, r3
st_n:
    mov.b   @r1+, r0
    extu.b  r0, r0
    mov     #32, r4
    cmp/hs  r4, r0
    bf      st_bad
    mov     #127, r4
    cmp/hs  r4, r0
    bf      st_ok
st_bad:
    mov     #46, r0             ! '.'
st_ok:
    mov.b   r0, @r2
    dt      r3
    bf/s    st_n
    add     #1, r2
    add     #32, r8
    li      r0, 0x400
    add     r0, r9
    add     #1, r10
    mov     r10, r0
    cmp/eq  #6, r0
    bf      st_d
    ! flags: bit 0 controller on A (DEVINFO 0x05, function bit 0x01000000),
    ! bit 1 storage in A1 (0x05, 0x02000000)
    mov     #0, r3
    li      r1, RES_DEV
    mov.l   @r1, r0
    extu.b  r0, r0
    cmp/eq  #5, r0
    bf      st_f1
    mov.l   @(4,r1), r0
    li      r2, 0x01000000
    tst     r2, r0
    bt      st_f1
    mov     #1, r3
st_f1:
    mov.l   @(32,r1), r0
    extu.b  r0, r0
    cmp/eq  #5, r0
    bf      st_f2
    mov.l   @(36,r1), r0
    li      r2, 0x02000000
    tst     r2, r0
    bt      st_f2
    mov     #2, r0
    or      r0, r3
st_f2:
    li      r1, RES_MISC
    mov.l   r3, @(12,r1)
    LEAVE
    .pool

setup_page:
    ENTER
    li      r1, args
    li      r2, vid_info
    mov.l   @r2, r0
    mov.l   r0, @r1
    mov.l   @(4,r2), r0
    shll2   r0
    li      r3, mode_names
    add     r3, r0
    mov.l   r0, @(4,r1)
    li      r2, CCR
    mov.l   @r2, r0
    mov.l   r0, @(8,r1)
    li      r2, pmc_ok
    mov.l   @r2, r0
    mov.l   r0, @(12,r1)
    li      r4, fmt_s1
    mov     #PG_SETUP, r5
    mov     #3, r6
    li      r7, C_WHITE
    CALL    emit
    ! vblank Hz by a nominal 12.5 MHz TMU0, CPU cycles per vblank
    li      r8, RES_MISC
    li      r1, args
    mov.l   @r8, r0
    mov.l   r0, @r1
    li      r4, 120 * 12500000
    li      r5, 10000
    mov.l   @r8, r6
    CALL    ratio
    li      r1, args
    mov.l   r0, @(4,r1)
    li      r4, fmt_s2
    mov     #PG_SETUP, r5
    mov     #4, r6
    li      r7, C_WHITE
    CALL    emit
    mov.l   @(4,r8), r4
    mov     #1, r5
    li      r6, 120
    CALL    ratio
    li      r1, args
    mov.l   r0, @r1
    mov.l   @(4,r8), r4
    li      r5, 10000
    mov.l   @r8, r6
    CALL    ratio
    li      r1, args
    mov.l   r0, @(4,r1)
    li      r4, fmt_s3
    mov     #PG_SETUP, r5
    mov     #5, r6
    li      r7, C_WHITE
    CALL    emit
    li      r4, fmt_s4
    mov     #PG_SETUP, r5
    mov     #7, r6
    li      r7, C_CYAN
    CALL    emit_plain
    ! devices
    mov     #0, r9
    li      r10, RES_DEV
sp_d:
    li      r1, args
    li      r2, dev_names
    mov     r9, r0
    shll2   r0
    add     r2, r0
    mov.l   r0, @r1
    mov.l   @r10, r0
    mov     r0, r3
    extu.b  r0, r0
    mov.l   r0, @(4,r1)
    mov     r3, r0
    cmp/eq  #-1, r0
    bt      sp_none
    mov.l   @(4,r10), r0
    mov.l   r0, @(8,r1)
    mov     r10, r0
    add     #8, r0
    mov.l   r0, @(12,r1)
    bra     sp_e
    nop
sp_none:
    mov     #0, r0
    mov.l   r0, @(8,r1)
    li      r0, str_none16
    mov.l   r0, @(12,r1)
sp_e:
    li      r4, fmt_s5
    mov     #PG_SETUP, r5
    mov     r9, r6
    add     #8, r6
    li      r7, C_WHITE
    CALL    emit
    add     #32, r10
    add     #1, r9
    mov     r9, r0
    cmp/eq  #6, r0
    bf      sp_d
    li      r1, RES_MISC
    mov.l   @(12,r1), r0
    mov     r0, r2
    and     #1, r0
    li      r1, args
    mov.l   r0, @r1
    mov     r2, r0
    shlr    r0
    and     #1, r0
    mov.l   r0, @(4,r1)
    li      r4, fmt_s6
    mov     #PG_SETUP, r5
    mov     #15, r6
    li      r7, C_WHITE
    CALL    emit
    li      r4, fmt_s7
    mov     #PG_SETUP, r5
    mov     #17, r6
    li      r7, C_GREY
    CALL    emit_plain
    li      r4, fmt_s8
    mov     #PG_SETUP, r5
    mov     #18, r6
    li      r7, C_GREY
    CALL    emit_plain
    LEAVE
    .pool

! ============================================================================
! 2. Sound RAM clear.  Each test: ARM7 held (or loaded and running), 64
! marker words written across the range, then the range is cleared and
! timed (CPU cycles), the ARM's loop count read, the markers checked.
! snd_tests entries (24 bytes): name, kernel, start offset, bytes, ARM mode
! (-1 held, 0 spin, 1 load/store loop), 0
! ============================================================================
snd_section:
    ENTER
    mov     #PG_SND, r4
    CALL    show_page
    ! zero buffer for the G2 DMA kernel
    li      r1, ZERO_BUF
    li      r2, 0x10000 / 4
    mov     #0, r0
ss_z:
    mov.l   r0, @r1
    dt      r2
    bf/s    ss_z
    add     #4, r1
    ! ARM7 loop rate with the SH-4 idle: 100 ms
    mov     #2, r4
    mov     #99, r5
    CALL    diag_where
    mov     #1, r4
    CALL    arm_load
    mov     #0, r4
    CALL    arm_reset
    mov     #100, r4
    CALL    wait_ms
    li      r4, ARM_PAR + 4
    CALL    aram_r
    li      r1, RES_MISC
    mov.l   r0, @(8,r1)
    mov     #1, r4
    CALL    arm_reset
    li      r2, RES_MISC
    mov.l   @(8,r2), r4         ! count per 100 ms -> per ms x 10
    mov     #1, r5
    mov     #10, r6
    CALL    ratio
    li      r1, args
    mov.l   r0, @r1
    li      r4, fmt_armidle
    mov     #PG_SND, r5
    mov     #15, r6
    li      r7, C_WHITE
    CALL    emit_now
    mov     #0, r8
ss_t:
    mov     #2, r4
    mov     r8, r5
    CALL    diag_where
    mov     r8, r4
    CALL    snd_running
    mov     r8, r4
    CALL    snd_test
    mov     r8, r4
    CALL    snd_row
    add     #1, r8
    mov     r8, r0
    cmp/eq  #NSND - 1, r0       ! the last (no FIFO wait) runs after Maple
    bf      ss_t
    li      r4, fmt_snd_n1
    mov     #PG_SND, r5
    mov     #17, r6
    li      r7, C_GREY
    CALL    emit_plain
    li      r4, fmt_snd_n2
    mov     #PG_SND, r5
    mov     #18, r6
    li      r7, C_GREY
    CALL    emit_plain
    li      r4, fmt_snd_n3
    mov     #PG_SND, r5
    mov     #19, r6
    li      r7, C_GREY
    CALL    emit_plain
    li      r4, fmt_snd_n4
    mov     #PG_SND, r5
    mov     #20, r6
    li      r7, C_GREY
    CALL    emit_plain
    LEAVE
    .pool

! snd_last: the no-FIFO-wait clear, the riskiest test, after everything else
! has been measured (if the bus locked up, pages 1-4 are already on screen)
snd_last:
    ENTER
    mov     #PG_SND, r4
    CALL    show_page
    mov     #2, r4
    mov     #NSND - 1, r5
    CALL    diag_where
    mov     #NSND - 1, r4
    CALL    snd_running
    mov     #NSND - 1, r4
    CALL    snd_test
    mov     #NSND - 1, r4
    CALL    snd_row
    LEAVE
    .pool

snd_desc:
    mov     #24, r0
    mul.l   r0, r4
    sts     macl, r0
    li      r1, snd_tests
    rts
    add     r1, r0
    .pool

snd_running:
    ENTER
    mov     r4, r8
    CALL    snd_desc
    mov.l   @r0, r0
    li      r1, args
    mov.l   r0, @r1
    li      r4, fmt_snd_run
    mov     #PG_SND, r5
    mov     r8, r6
    add     #3, r6
    li      r7, C_ORANGE
    mov     r6, r9
    CALL    emit_plain
    li      r1, cur_page
    mov.l   @r1, r0
    cmp/eq  #PG_SND, r0
    bf      sr_out
    mov     #PG_SND, r4
    mov     r9, r5
    CALL    draw_row
sr_out:
    LEAVE
    .pool

snd_test:
    ENTER
    mov     r4, r8
    CALL    snd_desc
    mov     r0, r9              ! descriptor
    mov.l   @(16,r9), r0
    cmp/pz  r0
    bf      sn_held
    mov     r0, r4
    CALL    arm_load
    bra     sn_mark
    nop
sn_held:
    mov     #1, r4
    CALL    arm_reset
sn_mark:
    ! markers: 64 words, stride bytes / 64
    mov.l   @(8,r9), r10
    mov.l   @(12,r9), r11
    shlr2   r11
    shlr2   r11
    shlr2   r11                 ! stride
    mov     #64, r12
sn_m:
    mov     r10, r4
    li      r5, MARK32
    CALL    aram_w
    add     r11, r10
    dt      r12
    bf      sn_m
    mov.l   @(16,r9), r0
    cmp/pz  r0
    bf      sn_go
    mov     #0, r4
    CALL    arm_reset
    mov     #1, r4
    CALL    wait_ms
sn_go:
    CALL    g2_wait
    CALL    cyc_now
    mov     r0, r12
    mov.l   @(4,r9), r0
    mov.l   @(8,r9), r4
    li      r1, ARAM
    add     r1, r4
    mov.l   @(12,r9), r5
    jsr     @r0
    nop
    mov     r0, r13             ! kernel result (-1: DMA timeout)
    CALL    cyc_now
    sub     r12, r0
    mov     r0, r12             ! cycles
    mov     #0, r14
    mov.l   @(16,r9), r0
    cmp/pz  r0
    bf      sn_chk
    li      r4, ARM_PAR + 4
    CALL    aram_r
    mov     r0, r14
    mov     #1, r4
    CALL    arm_reset
sn_chk:
    mov.l   @(8,r9), r10
    mov     #64, r11
    mov     #0, r2
    li      r1, sn_bad
    mov.l   r2, @r1
sn_c:
    mov     r10, r4
    CALL    aram_r
    tst     r0, r0
    bt      sn_c0
    li      r1, sn_bad
    mov.l   @r1, r2
    add     #1, r2
    mov.l   r2, @r1
sn_c0:
    mov.l   @(12,r9), r0
    shlr2   r0
    shlr2   r0
    shlr2   r0
    add     r0, r10
    dt      r11
    bf      sn_c
    li      r1, sn_bad
    mov.l   @r1, r3
    mov     #89, r2             ! Y
    tst     r3, r3
    bt      sn_r1
    mov     #78, r2             ! N
sn_r1:
    mov     r13, r0
    cmp/eq  #-1, r0
    bf      sn_r2
    mov     #84, r2             ! T
sn_r2:
    mov     r8, r0
    shll2   r0
    shll2   r0
    shll    r0
    li      r1, RES_SND
    add     r0, r1
    mov.l   r12, @r1
    mov.l   r2, @(4,r1)
    mov.l   r14, @(8,r1)
    mov.l   @(12,r9), r0
    mov.l   r0, @(12,r1)
    mov.l   r3, @(16,r1)
    LEAVE
    .pool

! snd_row(r4 = test): name, ms, cycles per 32-bit word, Y/N/T, ARM loop
! iterations per ms (x10)
snd_row:
    ENTER
    mov     r4, r8
    CALL    snd_desc
    mov     r0, r9
    mov     r8, r0
    shll2   r0
    shll2   r0
    shll    r0
    li      r10, RES_SND
    add     r0, r10
    li      r1, args
    mov.l   @r9, r0
    mov.l   r0, @r1
    mov.l   @r10, r4
    mov     #100, r5
    li      r6, 199490
    CALL    ratio
    li      r1, args
    mov.l   r0, @(4,r1)
    mov.l   @r10, r4
    mov     #40, r5
    mov.l   @(12,r10), r6
    CALL    ratio
    li      r1, args
    mov.l   r0, @(8,r1)
    mov.l   @(4,r10), r0
    mov.l   r0, @(12,r1)
    mov.l   @(8,r10), r4
    li      r5, 1994900
    mov.l   @r10, r6
    CALL    ratio
    li      r1, args
    mov.l   r0, @(16,r1)
    li      r4, fmt_snd
    mov     #PG_SND, r5
    mov     r8, r6
    add     #3, r6
    li      r7, C_WHITE
    CALL    emit_now
    LEAVE
    .pool

! ---- sound RAM clear kernels: r4 = P2 address in sound RAM, r5 = bytes ----

! The shape of the Katana SDK's sdSndMemClear -> syG2Write(src, 0xA0800000,
! 4, 0x80000, src step 0, dst step 1): a C loop that keeps its variables on
! the stack, every 8th store first calls the G2 FIFO wait and, for an
! address in 0x00700000-0x01000000, the AICA FIFO wait (each a loop around
! a status-read function, counting its calls), then loads the source word
! and stores it.  Written from the disassembly's access pattern (own code).
k_sdk:
    ENTER
    add     #-20, r15
    mov     #0, r0
    mov.l   r0, @r15            ! i
    mov.l   r4, @(4,r15)        ! dst
    li      r0, sdk_zero
    mov.l   r0, @(8,r15)        ! src
    mov     #0, r0
    mov.l   r0, @(12,r15)       ! src step
    mov     #4, r0
    mov.l   r0, @(16,r15)       ! dst step
    mov     r5, r9
    shlr2   r9                  ! count
    mov     #7, r12
    li      r13, 0x1FFFFFFF
    li      r14, 0x00700000
    li      r10, sdk_wait_aica
    li      r11, sdk_wait_g2
ks_l:
    mov.l   @r15, r3
    tst     r3, r12
    bf      ks_s
    mov.l   @(4,r15), r8
    jsr     @r11
    and     r13, r8
    cmp/hs  r14, r8
    bf      ks_s
    mov.l   ks_k1, r2
    cmp/hi  r2, r8
    bt      ks_s
    jsr     @r10
    nop
ks_s:
    mov.l   @(8,r15), r3
    mov.l   @(4,r15), r1
    mov.l   @r3, r2
    mov.l   r2, @r1
    mov.l   @(8,r15), r1
    mov.l   @(12,r15), r3
    add     r3, r1
    mov.l   r1, @(8,r15)
    mov.l   @(4,r15), r0
    mov.l   @(16,r15), r2
    add     r2, r0
    mov.l   r0, @(4,r15)
    mov.l   @r15, r3
    add     #1, r3
    cmp/ge  r9, r3
    bf/s    ks_l
    mov.l   r3, @r15
    add     #20, r15
    mov     #0, r0
    LEAVE
    .align 4
ks_k1:
    .long   0x01000000
    .pool

sdk_wait_g2:
    mov.l   r14, @-r15
    mov.l   r13, @-r15
    sts.l   pr, @-r15
    add     #-4, r15
    li      r14, sdk_empty_g2
    li      r13, sdk_gptr
swg_l:
    jsr     @r14
    mov     r15, r4
    mov.l   @r15, r0
    cmp/eq  #1, r0
    bf      swg_l
    mov.w   swg_k, r0
    mov.l   @r13, r2
    mov.l   @(r0,r2), r3
    add     #1, r3
    mov.l   r3, @(r0,r2)
    mov.l   @r15, r0
    cmp/eq  #1, r0
    bf      swg_l
    mov     #0, r0
    add     #4, r15
    lds.l   @r15+, pr
    mov.l   @r15+, r13
    rts
    mov.l   @r15+, r14
swg_k:
    .word   0x10C
    .align 4
    .pool

sdk_wait_aica:
    mov.l   r14, @-r15
    mov.l   r13, @-r15
    sts.l   pr, @-r15
    add     #-4, r15
    li      r14, sdk_empty_aica
    li      r13, sdk_gptr
swa_l:
    jsr     @r14
    mov     r15, r4
    mov.l   @r15, r0
    cmp/eq  #1, r0
    bf      swa_l
    mov.w   swa_k, r0
    mov.l   @r13, r2
    mov.l   @(r0,r2), r3
    add     #1, r3
    mov.l   r3, @(r0,r2)
    mov.l   @r15, r0
    cmp/eq  #1, r0
    bf      swa_l
    mov     #0, r0
    add     #4, r15
    lds.l   @r15+, pr
    mov.l   @r15+, r13
    rts
    mov.l   @r15+, r14
swa_k:
    .word   0x110
    .align 4
    .pool

! status functions: *r4 = 1 if the FIFO is empty (G2: bit 4, AICA: bit 0)
sdk_empty_g2:
    mov.l   seg_k, r2
    mov.l   @r2, r0
    tst     #16, r0
    movt    r3
    mov.l   r3, @r4
    rts
    mov     #0, r0
    .align 4
seg_k:
    .long   G2_FIFO
sdk_empty_aica:
    mov.l   sea_k, r2
    mov.l   @r2, r0
    tst     #1, r0
    movt    r3
    mov.l   r3, @r4
    rts
    mov     #0, r0
    .align 4
sea_k:
    .long   G2_FIFO

! tight loop: wait for the FIFOs, then 8 x 32-bit stores
k_w32w8:
    li      r3, G2_FIFO
    shlr2   r5
    shlr2   r5
    shlr    r5
    mov     #0, r6
kw8_l:
    mov.l   @r3, r0
    tst     #0x11, r0
    bf      kw8_l
    mov.l   r6, @r4
    mov.l   r6, @(4,r4)
    mov.l   r6, @(8,r4)
    mov.l   r6, @(12,r4)
    mov.l   r6, @(16,r4)
    mov.l   r6, @(20,r4)
    mov.l   r6, @(24,r4)
    mov.l   r6, @(28,r4)
    dt      r5
    bf/s    kw8_l
    add     #32, r4
    rts
    mov     #0, r0
    .pool

! a FIFO wait before every 32-bit store
k_w32w1:
    li      r3, G2_FIFO
    shlr2   r5
    mov     #0, r6
kw1_l:
    mov.l   @r3, r0
    tst     #0x11, r0
    bf      kw1_l
    mov.l   r6, @r4
    dt      r5
    bf/s    kw1_l
    add     #4, r4
    rts
    mov     #0, r0
    .pool

! 16-bit stores, a FIFO wait every 8
k_w16w8:
    li      r3, G2_FIFO
    shlr2   r5
    shlr2   r5
kw16_l:
    mov.l   @r3, r0
    tst     #0x11, r0
    bf      kw16_l
    mov     #0, r0
    mov.w   r0, @r4
    mov.w   r0, @(2,r4)
    mov.w   r0, @(4,r4)
    mov.w   r0, @(6,r4)
    mov.w   r0, @(8,r4)
    mov.w   r0, @(10,r4)
    mov.w   r0, @(12,r4)
    mov.w   r0, @(14,r4)
    dt      r5
    bf/s    kw16_l
    add     #16, r4
    rts
    mov     #0, r0
    .pool

! 32-bit stores with no FIFO wait at all
k_w32nw:
    shlr2   r5
    shlr2   r5
    shlr    r5
    mov     #0, r6
kwn_l:
    mov.l   r6, @r4
    mov.l   r6, @(4,r4)
    mov.l   r6, @(8,r4)
    mov.l   r6, @(12,r4)
    mov.l   r6, @(16,r4)
    mov.l   r6, @(20,r4)
    mov.l   r6, @(24,r4)
    mov.l   r6, @(28,r4)
    dt      r5
    bf/s    kwn_l
    add     #32, r4
    rts
    mov     #0, r0
    .pool

! G2 DMA from 64 KB of zeros, one 64 KB chunk after another -> r0 = 0, or
! -1 if a chunk timed out
k_dma:
    ENTER
    li      r8, 0x1FFFFFFF
    and     r4, r8              ! G2 (physical) address
    mov     r5, r9
    shlr16  r9                  ! chunks
kd_l:
    mov     #0, r4
    li      r5, ZERO_BUF & 0x1FFFFFFF
    mov     r8, r6
    li      r7, 0x10000
    CALL    g2dma
    cmp/eq  #-1, r0
    bt      kd_out
    li      r0, 0x10000
    add     r0, r8
    dt      r9
    bf      kd_l
    mov     #0, r0
kd_out:
    LEAVE
    .pool

! ---- G2 DMA (probe4.s's g2dma without the G2APRO retry) ----
    .equ G2DMA,     0xA05F7800
    .equ DMA_TMO,   625000          ! 50 ms of TMU0

! wait_ist(r4 = ISTNRM bit mask, r5 = start cycles) -> r0 = cycles, or -1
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

! g2dma(r4 = direction 0 to AICA, r5 = system address (physical),
!   r6 = G2 address, r7 = length) -> r0 = cycles or -1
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
    li      r4, 0x8000
    mov     r14, r5
    CALL    wait_ist
    mov     r0, r14
    cmp/eq  #-1, r0
    bf      g2d_out
    mov     #0, r0
    mov.l   r0, @(20,r13)       ! EN = 0 (abandon)
g2d_out:
    mov     r14, r0
    LEAVE
    .pool

! ============================================================================
! 3. Maple.  Registers as the game sets them (MDTSEL 0: started by the CPU,
! MDAPRO 0x615540FF, MSYS 0xC3500000: 2 Mbps, timeout 50000).
! Frame descriptors (24 bytes): port, recipient (0x20 main unit, 0x01 /
! 0x02 sub-unit; the port is added), command, data words, data 0, data 1;
! the list ends with port -1.  Each frame gets its own 0x400-byte receive
! buffer (frame i at MAPLE_RX + i * 0x400).
! ============================================================================
maple_init:
    li      r1, MAPLE_REG
    mov     #0, r0
    mov.l   r0, @(24,r1)        ! MDST
    mov.l   r0, @(20,r1)        ! MDEN
    mov.l   r0, @(16,r1)        ! MDTSEL
    li      r2, MAPLE_REG + 0x8C
    li      r0, 0x615540FF
    mov.l   r0, @r2             ! MDAPRO
    li      r2, MAPLE_REG + 0x80
    li      r0, 0xC3500000
    mov.l   r0, @r2             ! MSYS
    li      r0, MAPLE_TX & 0x1FFFFFFF
    mov.l   r0, @(4,r1)         ! MDSTAR
    mov     #1, r0
    rts
    mov.l   r0, @(20,r1)        ! MDEN
    .pool

! maple_build(r4 = descriptor list): command table at MAPLE_TX, receive
! buffers marked 0x12345678
maple_build:
    ENTER
    mov     r4, r8
    li      r9, MAPLE_TX
    mov     #0, r10
    li      r11, MAPLE_RX
mb_l:
    mov.l   @r8, r0
    cmp/eq  #-1, r0
    bt      mb_out
    mov     r0, r12             ! port
    mov.l   @(12,r8), r13       ! data words
    mov     r12, r0
    shll16  r0
    or      r13, r0
    mov.l   @(24,r8), r1        ! next entry's port: -1 = this one is last
    mov     r1, r2
    add     #1, r2
    tst     r2, r2
    bf      mb_nl
    li      r1, 0x80000000
    or      r1, r0
mb_nl:
    mov.l   r0, @r9
    mov     r11, r0
    li      r1, 0x1FFFFFFF
    and     r1, r0
    mov.l   r0, @(4,r9)         ! receive buffer (physical)
    mov.l   @(8,r8), r0         ! command
    mov.l   @(4,r8), r1         ! recipient
    mov     r12, r2
    shll2   r2
    shll2   r2
    shll2   r2                  ! port << 6
    or      r2, r1
    shll8   r1
    or      r1, r0
    mov     r12, r1             ! sender: port << 6
    shll2   r1
    shll2   r1
    shll2   r1
    shll16  r1
    or      r1, r0
    mov     r13, r1
    shll16  r1
    shll8   r1
    or      r1, r0
    mov.l   r0, @(8,r9)
    add     #12, r9
    mov     r13, r0
    tst     r0, r0
    bt      mb_mark
    mov.l   @(16,r8), r1
    mov.l   r1, @r9
    add     #4, r9
    cmp/eq  #1, r0
    bt      mb_mark
    mov.l   @(20,r8), r1
    mov.l   r1, @r9
    add     #4, r9
mb_mark:
    li      r0, 0x12345678
    mov.l   r0, @r11
    mov.l   r0, @(4,r11)
    mov.l   r0, @(8,r11)
    li      r0, 0x400
    add     r0, r11
    add     #24, r8
    bra     mb_l
    add     #1, r10
mb_out:
    li      r1, maple_nframes
    mov.l   r10, @r1
    LEAVE
    .pool

! maple_run: wait for vblank-in, start the DMA, poll ISTNRM bit 12 (Maple
! DMA end) and SB_MDST until both are seen or 50 ms pass.  mres: +0 cycles
! to the end interrupt (-1 none), +4 cycles until MDST read 0 (-1 never),
! +8 scanline at the start, +12 scanline when the interrupt bit was seen
maple_run:
    ENTER
    li      r8, MAPLE_REG
    li      r1, TCNT0           ! a DMA still running: wait (bounded)
    mov.l   @r1, r13
mr_idle:
    mov.l   @(24,r8), r0
    tst     #1, r0
    bt      mr_go
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r13, r1
    sub     r0, r1
    li      r2, DMA_TMO
    cmp/hs  r2, r1
    bf      mr_idle
mr_go:
    CALL    wait_vbl
    li      r1, ISTNRM
    li      r0, 0x1000
    mov.l   r0, @r1
    li      r1, SPG_STATUS
    mov.l   @r1, r12
    li      r0, 0x3FF
    and     r0, r12
    li      r1, TCNT0
    mov.l   @r1, r13
    CALL    cyc_now
    mov     r0, r9
    mov     #1, r0
    mov.l   r0, @(24,r8)        ! MDST = 1: start
    mov     #-1, r10
    mov     #-1, r11
    mov     #0, r14
mr_l:
    li      r1, ISTNRM
    mov.l   @r1, r0
    li      r2, 0x1000
    tst     r2, r0
    bt      mr_nist
    mov     r10, r0
    cmp/eq  #-1, r0
    bf      mr_nist
    CALL    cyc_now
    sub     r9, r0
    mov     r0, r10
    li      r1, SPG_STATUS
    mov.l   @r1, r14
    li      r0, 0x3FF
    and     r0, r14
mr_nist:
    mov.l   @(24,r8), r0
    tst     #1, r0
    bf      mr_nmd
    mov     r11, r0
    cmp/eq  #-1, r0
    bf      mr_nmd
    CALL    cyc_now
    sub     r9, r0
    mov     r0, r11
mr_nmd:
    mov     r10, r0
    cmp/eq  #-1, r0
    bt      mr_tmo
    mov     r11, r0
    cmp/eq  #-1, r0
    bf      mr_done
mr_tmo:
    li      r1, TCNT0
    mov.l   @r1, r0
    mov     r13, r1
    sub     r0, r1
    li      r2, DMA_TMO
    cmp/hs  r2, r1
    bf      mr_l
mr_done:
    li      r1, ISTNRM
    li      r0, 0x1000
    mov.l   r0, @r1
    li      r1, mres
    mov.l   r10, @r1
    mov.l   r11, @(4,r1)
    mov.l   r12, @(8,r1)
    mov.l   r14, @(12,r1)
    LEAVE
    .pool

! mpl_test(r4 = test).  mpl_tests entries (16 bytes): descriptor, name,
! needs a memory card in A1, 0.  RES_MPL + 64 * test: +0 min, +4 median,
! +8 max cycles to the end interrupt, +12 median cycles until MDST = 0,
! +16 median start line, +20 median end line, +24 timeouts, +28 the first
! byte (response code) of up to 4 frames' answers, +32 skipped, +36 frames,
! +40/+44 words 1-2 of frame 0's answer
mpl_test:
    ENTER
    mov     r4, r8
    shll2   r4
    shll2   r4
    li      r1, mpl_tests
    add     r1, r4
    mov     r4, r9              ! entry
    mov     r8, r0
    shll2   r0
    shll2   r0
    shll2   r0
    li      r10, RES_MPL
    add     r0, r10             ! results
    mov.l   @(8,r9), r0
    tst     r0, r0
    bt      mt_run
    li      r1, RES_MISC
    mov.l   @(12,r1), r0
    tst     #2, r0
    bf      mt_run
    mov     #1, r0
    bra     mt_out
    mov.l   r0, @(32,r10)       ! skipped: no memory card in A1
mt_run:
    mov.l   @r9, r4
    CALL    maple_build
    li      r1, maple_nframes
    mov.l   @r1, r0
    mov.l   r0, @(36,r10)
    mov     #0, r11             ! repetition
    mov     #0, r12             ! timeouts
mt_l:
    CALL    maple_run
    li      r1, mres
    mov     r11, r0
    shll2   r0
    mov.l   @r1, r2
    li      r3, a_ist
    mov.l   r2, @(r0,r3)
    mov     r2, r3
    add     #1, r3
    tst     r3, r3
    bf      mt_nt
    add     #1, r12
mt_nt:
    mov.l   @(4,r1), r2
    li      r3, a_md
    mov.l   r2, @(r0,r3)
    mov.l   @(8,r1), r2
    li      r3, a_l0
    mov.l   r2, @(r0,r3)
    mov.l   @(12,r1), r2
    li      r3, a_l1
    mov.l   r2, @(r0,r3)
    add     #1, r11
    li      r0, NREP
    cmp/eq  r0, r11
    bf      mt_l
    mov.l   r12, @(24,r10)
    li      r4, a_ist
    li      r5, NREP
    CALL    sort_u32
    li      r4, a_md
    li      r5, NREP
    CALL    sort_u32
    li      r4, a_l0
    li      r5, NREP
    CALL    sort_u32
    li      r4, a_l1
    li      r5, NREP
    CALL    sort_u32
    li      r1, a_ist
    mov.l   @r1, r0
    mov.l   r0, @r10
    mov     #NREP // 2 * 4, r0
    mov.l   @(r0,r1), r2
    mov.l   r2, @(4,r10)
    mov     #NREP * 4 - 4, r0
    mov.l   @(r0,r1), r2
    mov.l   r2, @(8,r10)
    mov     #NREP // 2 * 4, r0
    li      r1, a_md
    mov.l   @(r0,r1), r2
    mov.l   r2, @(12,r10)
    li      r1, a_l0
    mov.l   @(r0,r1), r2
    mov.l   r2, @(16,r10)
    li      r1, a_l1
    mov.l   @(r0,r1), r2
    mov.l   r2, @(20,r10)
    ! response codes of the last run: byte 0 of each frame's first word
    li      r1, MAPLE_RX
    li      r2, 0x400
    mov     #0, r3
    mov     #0, r4
mt_rc:
    mov.l   @r1, r0
    extu.b  r0, r0
    mov     r4, r5
    shll2   r5
    shll    r5                  ! 8 * frame
    shld    r5, r0
    or      r0, r3
    add     r2, r1
    add     #1, r4
    mov     r4, r0
    cmp/eq  #4, r0
    bf      mt_rc
    mov.l   r3, @(28,r10)
    li      r1, MAPLE_RX
    mov.l   @(4,r1), r0
    mov.l   r0, @(40,r10)
    mov.l   @(8,r1), r0
    mov.l   r0, @(44,r10)
mt_out:
    LEAVE
    .pool

mpl_section:
    ENTER
    mov     #PG_MPL1, r4
    CALL    show_page
    mov     #0, r8
ms_t:
    mov     #3, r4
    mov     r8, r5
    CALL    diag_where
    mov     r8, r4
    CALL    mpl_test
    mov     r8, r4
    CALL    mpl_rows
    add     #1, r8
    mov     r8, r0
    cmp/eq  #NMPL, r0
    bf      ms_t
    li      r4, fmt_mpl_n1
    mov     #PG_MPL1, r5
    mov     #15, r6
    li      r7, C_GREY
    CALL    emit_plain
    li      r4, fmt_mpl_n2
    mov     #PG_MPL1, r5
    mov     #16, r6
    li      r7, C_GREY
    CALL    emit_plain
    li      r4, fmt_mpl_n3
    mov     #PG_MPL1, r5
    mov     #17, r6
    li      r7, C_GREY
    CALL    emit_plain
    li      r4, fmt_mpl_n4
    mov     #PG_MPL2, r5
    mov     #15, r6
    li      r7, C_GREY
    CALL    emit_plain
    ! frame 0's answer words for the game frame (A GETCOND) and A1 MINFO
    li      r1, args
    li      r2, RES_MPL
    mov     #40, r0
    mov.l   @(r0,r2), r3
    mov.l   r3, @r1
    mov     #44, r0
    mov.l   @(r0,r2), r3
    mov.l   r3, @(4,r1)
    li      r4, fmt_mpl_raw
    mov     #PG_MPL2, r5
    mov     #17, r6
    li      r7, C_WHITE
    CALL    emit
    li      r1, args
    li      r2, RES_MPL + 8 * 64
    mov     #40, r0
    mov.l   @(r0,r2), r3
    mov.l   r3, @r1
    mov     #44, r0
    mov.l   @(r0,r2), r3
    mov.l   r3, @(4,r1)
    li      r4, fmt_mpl_raw2
    mov     #PG_MPL2, r5
    mov     #18, r6
    li      r7, C_WHITE
    CALL    emit
    LEAVE
    .pool

! mpl_rows(r4 = test): MAPLE 1 row (us min / median / max, start and end
! line, response code) and MAPLE 2 row (MDST, timeouts, frames, codes)
mpl_rows:
    ENTER
    mov     r4, r8
    shll2   r4
    shll2   r4
    li      r1, mpl_tests
    add     r1, r4
    mov     r4, r9
    mov     r8, r0
    shll2   r0
    shll2   r0
    shll2   r0
    li      r10, RES_MPL
    add     r0, r10
    li      r11, args
    mov.l   @(4,r9), r0
    mov.l   r0, @r11
    mov.l   @(32,r10), r0
    tst     r0, r0
    bt      mw_run
    li      r4, fmt_mpl_skip
    mov     #PG_MPL1, r5
    mov     r8, r6
    add     #3, r6
    li      r7, C_GREY
    CALL    emit_now
    li      r4, fmt_mpl_skip
    mov     #PG_MPL2, r5
    mov     r8, r6
    add     #3, r6
    li      r7, C_GREY
    CALL    emit_now
    bra     mw_out
    nop
mw_run:
    mov.l   @r10, r4
    CALL    us_of
    mov.l   r0, @(4,r11)
    mov.l   @(4,r10), r4
    CALL    us_of
    mov.l   r0, @(8,r11)
    mov.l   @(8,r10), r4
    CALL    us_of
    mov.l   r0, @(12,r11)
    mov.l   @(16,r10), r0
    mov.l   r0, @(16,r11)
    mov.l   @(20,r10), r0
    mov.l   r0, @(20,r11)
    mov.l   @(28,r10), r0
    extu.b  r0, r0
    mov.l   r0, @(24,r11)
    li      r4, fmt_mpl1
    mov     #PG_MPL1, r5
    mov     r8, r6
    add     #3, r6
    li      r7, C_WHITE
    CALL    emit_now
    mov.l   @(12,r10), r4
    CALL    us_of
    mov.l   r0, @(4,r11)
    mov.l   @(24,r10), r0
    mov.l   r0, @(8,r11)
    mov.l   @(36,r10), r0
    mov.l   r0, @(12,r11)
    mov.l   @(28,r10), r0
    mov.l   r0, @(16,r11)
    li      r4, fmt_mpl2
    mov     #PG_MPL2, r5
    mov     r8, r6
    add     #3, r6
    li      r7, C_WHITE
    CALL    emit
mw_out:
    LEAVE
    .pool

! ============================================================================
! 4. Summary and the optional filter page
! ============================================================================
! page_payload(r4 = page): qr_payload = the page's rows 0-23 (columns 0-37,
! spaces collapsed, trimmed; a row checksum as " #XY"; one per line), then "PCK xxxxxxxx" = FNV-1a of what
! precedes it.  -> r0 = PCK (also RES_PCK[page]); INFO+68 = length
page_payload:
    ENTER
    mov     r4, r8
    li      r9, qr_payload
    mov     #0, r10             ! row
pp_row:
    mov     r8, r4
    mov     r10, r5
    CALL    row_ptr
    mov     r0, r11
    mov.b   @r11, r0
    tst     r0, r0
    bt      pp_next
    mov     r11, r14            ! row start
    mov     #1, r12             ! previous char was a space (drop leading)
    mov     #38, r13
pp_c:
    mov.b   @r11+, r0
    extu.b  r0, r0
    tst     r0, r0
    bt      pp_eol
    cmp/eq  #32, r0
    bf      pp_put
    tst     r12, r12
    bf      pp_skip
    mov     #1, r12
    mov.b   r0, @r9
    bra     pp_skip
    add     #1, r9
pp_put:
    mov     #0, r12
    mov.b   r0, @r9
    add     #1, r9
pp_skip:
    dt      r13
    bf      pp_c
pp_eol:
    tst     r12, r12            ! drop one trailing space
    bt      pp_nl
    mov     r9, r1
    add     #-1, r1
    mov.b   @r1, r0
    cmp/eq  #32, r0
    bf      pp_nl
    mov     r1, r9
pp_nl:
    mov     r14, r1             ! a row checksum (columns 38-39): " #XY"
    add     #38, r1
    mov.b   @r1, r0
    cmp/eq  #32, r0
    bt      pp_nl2
    tst     r0, r0
    bt      pp_nl2
    mov.b   r0, @(2,r9)
    mov     #32, r0
    mov.b   r0, @r9
    mov     #35, r0
    mov.b   r0, @(1,r9)
    mov.b   @(1,r1), r0
    mov.b   r0, @(3,r9)
    add     #4, r9
pp_nl2:
    mov     #10, r0
    mov.b   r0, @r9
    add     #1, r9
pp_next:
    add     #1, r10
    mov     r10, r0
    cmp/eq  #24, r0
    bf      pp_row
    li      r4, qr_payload
    mov     r9, r5
    sub     r4, r5
    li      r6, 0x811C9DC5
    CALL    fnv
    mov     r0, r10
    li      r1, pck_txt         ! "PCK "
    mov.l   @r1, r0
    mov.b   r0, @r9
    shlr8   r0
    mov.b   r0, @(1,r9)
    shlr8   r0
    mov.b   r0, @(2,r9)
    shlr8   r0
    mov.b   r0, @(3,r9)
    add     #4, r9
    mov     r10, r4
    mov     #8, r5
    mov     r9, r6
    CALL    fmt_hex
    mov     r0, r9
    mov     #10, r0
    mov.b   r0, @r9
    add     #1, r9
    li      r1, qr_payload
    sub     r1, r9
    li      r1, INFO + 64
    mov.l   r9, @(4,r1)
    mov     r8, r0
    shll2   r0
    li      r1, RES_PCK
    mov.l   r10, @(r0,r1)
    mov     r10, r0
    LEAVE
    .pool

sum_page:
    ENTER
    mov     #0, r8
su_l:
    mov     r8, r4
    CALL    page_payload
    li      r1, args
    mov     r8, r2
    add     #1, r2
    mov.l   r2, @r1
    li      r3, page_short
    mov     r8, r2
    shll2   r2
    shll2   r2
    add     r3, r2
    mov.l   r2, @(4,r1)
    li      r2, INFO + 64
    mov.l   @(4,r2), r2
    mov.l   r2, @(8,r1)
    mov.l   r0, @(12,r1)
    li      r4, fmt_sum
    mov     #PG_SUM, r5
    mov     r8, r6
    add     #3, r6
    li      r7, C_WHITE
    CALL    emit
    add     #1, r8
    mov     r8, r0
    cmp/eq  #PG_SUM, r0
    bf      su_l
    li      r4, RES_PCK
    mov     #PG_SUM * 4, r5
    li      r6, 0x811C9DC5
    CALL    fnv
    li      r1, args
    mov.l   r0, @r1
    li      r4, fmt_total
    mov     #PG_SUM, r5
    mov     #8, r6
    li      r7, C_YELLOW
    CALL    emit
    li      r1, args
    li      r0, QR_VER
    mov.l   r0, @r1
    li      r0, QR_CAP
    mov.l   r0, @(4,r1)
    li      r4, fmt_qrinfo
    mov     #PG_SUM, r5
    mov     #10, r6
    li      r7, C_WHITE
    CALL    emit
    mov     #12, r9
    li      r10, sum_notes
su_n:
    mov.l   @r10+, r4
    tst     r4, r4
    bt      su_out
    mov     #PG_SUM, r5
    mov     r9, r6
    li      r7, C_GREY
    CALL    emit_plain
    bra     su_n
    add     #1, r9
su_out:
    LEAVE
    .pool

filt_page:
    ENTER
    mov     #3, r9
    li      r10, filt_notes
fp_n:
    mov.l   @r10+, r4
    tst     r4, r4
    bt      fp_s
    mov     #PG_FILT, r5
    mov     r9, r6
    li      r7, C_WHITE
    CALL    emit_plain
    bra     fp_n
    add     #1, r9
fp_s:
    li      r1, args
    li      r2, filt_plays
    mov.l   @r2, r0
    mov.l   r0, @r1
    li      r4, fmt_filt_st
    mov     #PG_FILT, r5
    mov     #20, r6
    li      r7, C_YELLOW
    CALL    emit
    LEAVE
    .pool

! tone_status(r4 = tone index): row 21 of the filter page, drawn at once
tone_status:
    ENTER
    li      r1, args
    mov     r4, r0
    add     #1, r0
    mov.l   r0, @r1
    mov     #N_TONES, r0
    mov.l   r0, @(4,r1)
    li      r2, tone_name_tab
    mov     r4, r0
    shll2   r0
    mov.l   @(r0,r2), r0
    mov.l   r0, @(8,r1)
    li      r4, fmt_tone
    mov     #PG_FILT, r5
    mov     #21, r6
    li      r7, C_ORANGE
    CALL    emit_plain
    ! the name is NUL-terminated: rowf copied it with %30A, so blank the
    ! rest of the row after the NUL before drawing
    mov     #PG_FILT, r4
    mov     #21, r5
    CALL    row_ptr
    mov     r0, r1
    mov     #40, r2
    mov     #0, r3
ts_l:
    mov.b   @r1, r0
    tst     r0, r0
    bf      ts_c
    mov     #1, r3
ts_c:
    tst     r3, r3
    bt      ts_n
    mov     #32, r0
    mov.b   r0, @r1
ts_n:
    dt      r2
    bf/s    ts_l
    add     #1, r1
    mov     #PG_FILT, r4
    mov     #21, r5
    CALL    row_ptr
    li      r1, 1280 * 16 * 21 + FB + TEXT_Y0 * 1280
    li      r2, 1280 * 16 / 4
    mov     #0, r0
ts_cl:
    mov.l   r0, @r1
    dt      r2
    bf/s    ts_cl
    add     #4, r1
    mov     #PG_FILT, r4
    mov     #21, r5
    CALL    draw_row
    LEAVE
    .pool

! filter_play: the tone sequence (probe5_gen.py list_tones), text view
filter_play:
    ENTER
    mov     #PG_FILT, r4
    CALL    show_page
    mov     #1, r4
    CALL    arm_reset
    li      r4, tone_samples
    CALL    run_list
    li      r4, tone_list
    CALL    run_list
    li      r4, aica_init_list
    CALL    run_list
    li      r1, filt_plays
    mov.l   @r1, r0
    add     #1, r0
    mov.l   r0, @r1
    CALL    filt_page
    mov     #PG_FILT, r4
    CALL    show_page
    LEAVE
    .pool

! ============================================================================
! 5. Viewer: QR view (0) and text view (1) of every page.  A next page,
! B previous, Y switch view, X on the filter page plays the tones.  No
! controller on port A: every screen in turn, AUTO_FIELDS each.
! ============================================================================
! draw_screen(r4 = page, r5 = view)
draw_screen:
    ENTER
    mov     r4, r8
    mov     r5, r9
    tst     r9, r9
    bt      ds_qr
    CALL    show_page
    bra     ds_out
    nop
ds_qr:
    li      r1, cur_page
    mov.l   r8, @r1
    CALL    clear_fb
    mov     r8, r4
    mov     #0, r5
    CALL    draw_row
    mov     r8, r4
    CALL    page_payload
    mov     r0, r10
    li      r4, qr_payload
    li      r1, INFO + 64
    mov.l   @(4,r1), r5
    CALL    qr_encode
    li      r1, INFO + 64
    li      r2, qr_cut
    mov.l   @r2, r0
    mov.l   r0, @(8,r1)
    li      r4, QR_X
    li      r5, QR_Y
    mov     #QR_SCALE, r6
    CALL    qr_draw
    ! side panel: columns 31-46
    li      r1, args
    mov     r8, r0
    add     #1, r0
    mov.l   r0, @r1
    mov     #NPAGES, r0
    mov.l   r0, @(4,r1)
    li      r4, fmt_side1
    li      r5, args
    CALL    side_row
    mov     #4, r4
    CALL    side_put
    li      r1, args
    li      r0, QR_VER
    mov.l   r0, @r1
    li      r4, fmt_side2
    li      r5, args
    CALL    side_row
    mov     #6, r4
    CALL    side_put
    li      r1, args
    li      r2, INFO + 64
    mov.l   @(4,r2), r0
    mov.l   r0, @r1
    li      r2, qr_cut
    mov.l   @r2, r0
    mov     #32, r3
    tst     r0, r0
    bt      ds_nc
    mov     #33, r3             ! '!' = cut
ds_nc:
    mov.l   r3, @(4,r1)
    li      r4, fmt_side3
    li      r5, args
    CALL    side_row
    mov     #7, r4
    CALL    side_put
    li      r1, args
    mov.l   r10, @r1
    li      r4, fmt_side4
    li      r5, args
    CALL    side_row
    mov     #8, r4
    CALL    side_put
    mov     #0, r9
ds_h:
    li      r1, side_help
    mov     r9, r0
    shll2   r0
    mov.l   @(r0,r1), r4
    tst     r4, r4
    bt      ds_hd
    li      r5, args
    CALL    side_row
    mov     r9, r4
    add     #11, r4
    CALL    side_put
    bra     ds_h
    add     #1, r9
ds_hd:
    li      r1, INFO
    mov.l   @(28,r1), r0
    add     #1, r0
    mov.l   r0, @(28,r1)
    mov     r8, r0
    shll    r0
    mov.l   r0, @(56,r1)
    li      r1, cur_stage
    mov.l   @r1, r4
    CALL    diag_stage
ds_out:
    LEAVE
    .pool

! side_row(r4 = format, r5 = args) -> linebuf (rowf)
side_row:
    li      r0, rowf
    jmp     @r0
    nop
    .pool

! side_put(r4 = screen row): linebuf's first 15 characters at column 31
side_put:
    ENTER
    mov     r4, r8
    li      r1, linebuf + 15
    mov     #0, r0
    mov.b   r0, @r1
    li      r4, linebuf
    mov     #31, r5
    mov     r8, r6
    li      r7, C_WHITE
    CALL    draw_str
    LEAVE
    .pool

viewer:
    ENTER
    li      r4, d_pad
    CALL    maple_build
    mov     #0, r8              ! page
    mov     #0, r9              ! view: QR first
    mov     #0, r10             ! buttons held before
    mov     #0, r11             ! auto counter
    li      r0, AUTO
    tst     r0, r0
    bt      vw_draw
    ! AUTO (emulator): every screen once, then the tones if asked
    mov     #0, r8
va_p:
    mov     #0, r9
va_v:
    mov     r8, r4
    mov     r9, r5
    CALL    draw_screen
    li      r12, AUTO_HOLD
va_w:
    CALL    wait_vbl
    dt      r12
    bf      va_w
    add     #1, r9
    mov     r9, r0
    cmp/eq  #2, r0
    bf      va_v
    add     #1, r8
    mov     r8, r0
    cmp/eq  #NPAGES, r0
    bf      va_p
    li      r0, AUTO_FILTER
    tst     r0, r0
    bt      va_done
    CALL    filter_play
    li      r4, d_pad
    CALL    maple_build
va_done:
    li      r1, INFO
    mov     #1, r0
    mov.l   r0, @(60,r1)
    mov     #0, r8
    mov     #0, r9
vw_draw:
    mov     r8, r4
    mov     r9, r5
    CALL    draw_screen
vw_l:
    CALL    maple_run           ! waits for vblank-in, then GETCOND port A
    li      r1, MAPLE_RX
    mov.l   @r1, r0
    extu.b  r0, r0
    cmp/eq  #8, r0
    bt      vw_pad
    ! no controller answer: auto cycle
    add     #1, r11
    li      r0, AUTO_FIELDS
    cmp/hs  r0, r11
    bf      vw_l
    mov     #0, r11
    mov     #1, r0
    xor     r0, r9
    tst     r9, r9
    bf      vw_draw
    add     #1, r8
    mov     r8, r0
    cmp/eq  #NPAGES, r0
    bf      vw_draw
    bra     vw_draw
    mov     #0, r8
vw_pad:
    mov     #0, r11
    li      r1, MAPLE_RX
    mov.l   @(8,r1), r0
    not     r0, r0
    extu.w  r0, r0              ! pressed (active low on the wire)
    mov     r0, r12
    mov     r10, r1
    not     r1, r1
    and     r1, r0              ! newly pressed
    mov     r12, r10
    mov     r0, r13
    tst     #4, r0              ! A: next page
    bt      vw_nb
    add     #1, r8
    mov     r8, r0
    cmp/eq  #NPAGES, r0
    bf      vw_draw
    bra     vw_draw
    mov     #0, r8
vw_nb:
    mov     r13, r0
    tst     #2, r0              ! B: previous page
    bt      vw_ny
    tst     r8, r8
    bf      vw_bd
    mov     #NPAGES, r8
vw_bd:
    bra     vw_draw
    add     #-1, r8
vw_ny:
    li      r1, 0x200           ! Y: switch view
    tst     r1, r13
    bt      vw_nx
    mov     #1, r0
    bra     vw_draw
    xor     r0, r9
vw_nx:
    li      r1, 0x400           ! X on the filter page: play the tones
    tst     r1, r13
    bt      vw_l
    mov     r8, r0
    cmp/eq  #PG_FILT, r0
    bf      vw_l
    CALL    filter_play
    li      r4, d_pad
    CALL    maple_build
    mov     #1, r9
    bra     vw_draw
    nop
    .pool

! ============================================================================
! Data
! ============================================================================
    .align 4
args:       .space 32
pmc_ok:     .long 0
cur_page:   .long 0
cur_stage:  .long 5
sn_bad:     .long 0
filt_plays: .long 0
maple_nframes: .long 0
mres:       .space 16
a_ist:      .space 4 * NREP
a_md:       .space 4 * NREP
a_l0:       .space 4 * NREP
a_l1:       .space 4 * NREP
sdk_zero:   .long 0
sdk_gptr:   .long sdk_gvars
sdk_gvars:  .space 0x120
pck_txt:    .ascii "PCK "
mode_names: .ascii "VGA NTSCPAL "
dev_names:  .ascii "A   A1  A2  B   C   D   "
str_none16: .ascii "-               "
    .align 4

! Maple frame descriptors: port, recipient, command, data words, data 0, 1
    .equ FN_CTRL,  0x01000000
    .equ FN_MEM,   0x02000000
d_scan:
    .long 0, 0x20, 1, 0, 0, 0
    .long 0, 0x01, 1, 0, 0, 0
    .long 0, 0x02, 1, 0, 0, 0
    .long 1, 0x20, 1, 0, 0, 0
    .long 2, 0x20, 1, 0, 0, 0
    .long 3, 0x20, 1, 0, 0, 0
    .long -1
d_game:                             ! the game's frame every vblank
    .long 0, 0x20, 9, 1, FN_CTRL, 0
    .long 1, 0x20, 1, 0, 0, 0
    .long 2, 0x20, 1, 0, 0, 0
    .long 3, 0x20, 1, 0, 0, 0
    .long -1
d_pad:
d_acond:
    .long 0, 0x20, 9, 1, FN_CTRL, 0
    .long -1
d_ainfo:
    .long 0, 0x20, 1, 0, 0, 0
    .long -1
d_binfo:
    .long 1, 0x20, 1, 0, 0, 0
    .long -1
d_cinfo:
    .long 2, 0x20, 1, 0, 0, 0
    .long -1
d_dinfo:
    .long 3, 0x20, 1, 0, 0, 0
    .long -1
d_a1info:
    .long 0, 0x01, 1, 0, 0, 0
    .long -1
d_a2info:
    .long 0, 0x02, 1, 0, 0, 0
    .long -1
d_a1minf:                           ! GETMINFO (read only), partition 0
    .long 0, 0x01, 0x0A, 2, FN_MEM, 0
    .long -1
d_a1bread:                          ! BREAD (read only) block 255 (root block)
    .long 0, 0x01, 0x0B, 2, FN_MEM, 0xFF000000
    .long -1

mpl_tests:
    .long d_game,    mn_game,  0, 0
    .long d_acond,   mn_acond, 0, 0
    .long d_ainfo,   mn_ainfo, 0, 0
    .long d_binfo,   mn_binfo, 0, 0
    .long d_cinfo,   mn_cinfo, 0, 0
    .long d_dinfo,   mn_dinfo, 0, 0
    .long d_a1info,  mn_a1inf, 0, 0
    .long d_a2info,  mn_a2inf, 0, 0
    .long d_a1minf,  mn_a1min, 1, 0
    .long d_a1bread, mn_a1brd, 1, 0
mn_game:    .ascii "GAME4 "
mn_acond:   .ascii "ACOND "
mn_ainfo:   .ascii "AINFO "
mn_binfo:   .ascii "BINFO "
mn_cinfo:   .ascii "CINFO "
mn_dinfo:   .ascii "DINFO "
mn_a1inf:   .ascii "A1INFO"
mn_a2inf:   .ascii "A2INFO"
mn_a1min:   .ascii "A1MINF"
mn_a1brd:   .ascii "A1BRD "
    .align 4

! sound RAM clear tests: name, kernel, start, bytes, ARM mode, 0
snd_tests:
    .long sn0, k_sdk,   0,          0x200000,              -1, 0
    .long sn1, k_w32w8, 0,          0x200000,              -1, 0
    .long sn2, k_w32w1, 0,          0x200000,              -1, 0
    .long sn3, k_w16w8, 0,          0x200000,              -1, 0
    .long sn4, k_dma,   0,          0x200000,              -1, 0
    .long sn5, k_sdk,   PART_START, 0x200000 - PART_START, -1, 0
    .long sn6, k_sdk,   PART_START, 0x200000 - PART_START, 0, 0
    .long sn7, k_sdk,   PART_START, 0x200000 - PART_START, 1, 0
    .long sn8, k_w32w8, PART_START, 0x200000 - PART_START, 1, 0
    .long sn9, k_dma,   PART_START, 0x200000 - PART_START, 1, 0
    .long sn10, k_w32nw, 0,         0x200000,              -1, 0
sn0:    .ascii "SDK 2M"
sn1:    .ascii "W32 W8"
sn2:    .ascii "W32 W1"
sn3:    .ascii "W16 W8"
sn4:    .ascii "DMA 2M"
sn5:    .ascii "SDK PT"
sn6:    .ascii "SDK SP"
sn7:    .ascii "SDK LD"
sn8:    .ascii "W32 LD"
sn9:    .ascii "DMA LD"
sn10:   .ascii "W32 NW"
    .align 4

page_sub:
    .long sub_setup, sub_snd, sub_mpl1, sub_mpl2, sub_sum, sub_filt
page_hdr:
    .long 0, hdr_snd, hdr_mpl1, hdr_mpl2, hdr_sum, 0
page_short:
    .ascii "SETUP           "
    .ascii "SOUND RAM CLEAR "
    .ascii "MAPLE 1         "
    .ascii "MAPLE 2         "
    .ascii "SUMMARY         "
    .ascii "FILTER          "
sum_notes:
    .long sm_a, sm_b, sm_c, sm_d, sm_e, sm_f, 0
filt_notes:
    .long fn_a, fn_b, fn_c, fn_d, fn_e, fn_f, fn_g, fn_h, fn_i, fn_j, 0
side_help:
    .long sh_a, sh_b, sh_c, sh_d, sh_e, 0

fmt_title:  .asciz "ILLBLEED HW PROBE 5  V5.000  PAGE %1D/%1D"
fmt_foot:   .asciz "A NEXT  B BACK  Y QR/TEXT  (CK = CHECK)"
sub_setup:  .asciz "SETUP: VIDEO, CLOCK, MAPLE DEVICES"
sub_snd:    .asciz "SOUND RAM CLEAR (2 MB, ALL ZERO)"
sub_mpl1:   .asciz "MAPLE DMA FROM VBLANK-IN (US)"
sub_mpl2:   .asciz "MAPLE DMA: MDST, TIMEOUTS, ANSWERS"
sub_sum:    .asciz "SUMMARY: PAGE CHECKSUMS"
sub_filt:   .asciz "OPTIONAL: AICA FILTER TEST TONES"
hdr_snd:    .asciz "TEST         MS CYC/4B OK  IT/MS"
hdr_mpl1:   .asciz "TEST    MIN   MED   MAX L0  L1  RC"
hdr_mpl2:   .asciz "TEST    MDST TO  N  CODES"
hdr_sum:    .asciz "PG NAME            LEN PCK"
fmt_s1:     .asciz "CABLE %1D %4A CCR %4X PMC %1D"
fmt_s2:     .asciz "VBL120 TK %8D HZ %8.4D"
fmt_s3:     .asciz "CYC/VBL %8D PMC/TK %7.4D"
fmt_s4:     .asciz "MAPLE DEVINFO: RC FN NAME"
fmt_s5:     .asciz "%2A RC %2X FN %8X %16A"
fmt_s6:     .asciz "PAD A %1D  MEMORY CARD A1 %1D"
fmt_s7:     .asciz "HZ: BY A NOMINAL 12.5 MHZ TMU0"
fmt_s8:     .asciz "CARD: READ-ONLY COMMANDS ONLY"
fmt_armidle: .asciz "ARM IDLE LOOP IT/MS   %7.1D"
fmt_snd_run: .asciz "%6A RUNNING ..."
fmt_snd:    .asciz "%6A %8.2D %6.1D %1C %7.1D"
fmt_snd_n1: .asciz "SDK=GAME LOOP, W8/W1=FIFO WAIT /8 /1"
fmt_snd_n2: .asciz "PT/SP/LD: LAST 2M-64K (ARM CODE AT 0)"
fmt_snd_n3: .asciz "SP/LD=ARM SPINS/RUNS A LOAD LOOP"
fmt_snd_n4: .asciz "NW=NO FIFO WAIT  IT/MS=ARM LOOPS/MS"
fmt_mpl1:   .asciz "%6A %5D %5D %5D %3D %3D %2X"
fmt_mpl2:   .asciz "%6A %5D %2D %2D %8X"
fmt_mpl_skip: .asciz "%6A SKIPPED: NO CARD IN A1"
fmt_mpl_n1: .asciz "US FROM MDST=1 TO ISTNRM BIT 12"
fmt_mpl_n2: .asciz "L0/L1 SCANLINE AT START/END"
fmt_mpl_n3: .asciz "RC 08 DATA 05 INFO FF NONE"
fmt_mpl_n4: .asciz "MDST US, TIMEOUTS, FRAMES, RC X4"
fmt_mpl_raw: .asciz "GAME4 A %8X %8X"
fmt_mpl_raw2: .asciz "A1MINF %8X %8X"
fmt_sum:    .asciz "P%1D %16A %4D %8X"
fmt_total:  .asciz "TOTAL P1-P4       %8X"
fmt_qrinfo: .asciz "QR VERSION %2D-M  CAPACITY %4D"
sm_a:       .asciz "SCAN THE QR CODE OF EVERY PAGE,"
sm_b:       .asciz "A = NEXT PAGE, Y = TEXT VIEW."
sm_c:       .asciz "EACH QR ENDS IN PCK = FNV-1A OF"
sm_d:       .asciz "ITS TEXT; TOTAL = FNV OF P1-P4."
sm_e:       .asciz "NO PAD: SCREENS CYCLE EVERY 8 S."
sm_f:       .asciz "PAGE 6 (TONES) IS OPTIONAL."
fn_a:       .asciz "PRESS X ON THIS PAGE TO PLAY"
fn_b:       .asciz "ABOUT 40 S OF TEST TONES THROUGH"
fn_c:       .asciz "THE AICA FILTER (GAME SETTINGS:"
fn_d:       .asciz "FLV 1902>1FF8, Q4, FAR 21)."
fn_e:       .asciz " "
fn_f:       .asciz "FOR AN AUDIO CAPTURE (ELGATO)."
fn_g:       .asciz "START THE RECORDING FIRST AND"
fn_h:       .asciz "TURN THE VOLUME DOWN: NOISE."
fn_i:       .asciz "STARTS AND ENDS WITH 3 BEEPS."
fn_j:       .asciz "SEE README: PROBE DISC 5."
fmt_filt_st: .asciz "PLAYED %2D TIMES"
fmt_tone:   .asciz "%2D/%2D %30A"
fmt_side1:  .asciz "PAGE %1D/%1D"
fmt_side2:  .asciz "QR V%2D-M"
fmt_side3:  .asciz "LEN %3D%1C"
fmt_side4:  .asciz "PCK %8X"
sh_a:       .asciz "A NEXT PAGE"
sh_b:       .asciz "B PREVIOUS"
sh_c:       .asciz "Y TEXT VIEW"
sh_d:       .asciz "X PLAY (PAGE 6)"
sh_e:       .asciz "SCAN THE QR"

    .align 4
    .include "probe5_data.s"
    .include "qr_tables_data.s"
qr_payload: .space 1024

    .assert end_of_program <= DIAG_SAVE - 0xA0000000 + 0x80000000, "program overlaps DIAG_SAVE"
end_of_program:
