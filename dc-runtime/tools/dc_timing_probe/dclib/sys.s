! ============================================================================
! dclib/sys.s - ccr_set, tmu_init (TMU0 at 12.5 MHz), wait_vbl
! Original work, MIT licence (illbleed-recomp, tools/dc_timing_probe).
! ============================================================================
! ----------------------------------------------------------------------------
! ccr_set(r4 = CCR value).  Must be called through its P2 alias
! (CALL ccr_set + P2OFS): the SH-4 requires CCR writes from P2 and 8
! instructions before a branch back to cached code.  Does nothing while
! ccr_disabled is non-zero ("safe" builds keep the boot state: caches off).
! ----------------------------------------------------------------------------
    .align 32
ccr_set:
    li      r1, ccr_disabled + P2OFS
    mov.l   @r1, r0
    tst     r0, r0
    bf      ccr_skip
    li      r1, CCR
    mov.l   r4, @r1
    .rept 8
    nop
    .endr
ccr_skip:
    rts
    nop
    .pool
    .align 4
ccr_disabled:
    .long 0

! ----------------------------------------------------------------------------
! tmu_init: TMU0 free-running at Pphi/4, others stopped.
! ----------------------------------------------------------------------------
tmu_init:
    li      r1, TMU_BASE
    mov     #0, r0
    mov.b   r0, @(4,r1)         ! TSTR = 0
    mov.b   r0, @r1             ! TOCR = 0
    mov.w   r0, @(16,r1)        ! TCR0 = 0: TPSC = Pphi/4, UNIE = 0
    mov     #-1, r2
    mov.l   r2, @(8,r1)         ! TCOR0
    mov.l   r2, @(12,r1)        ! TCNT0
    mov     #1, r0
    rts
    mov.b   r0, @(4,r1)         ! TSTR = 1 (start TMU0)
    .pool


! ----------------------------------------------------------------------------
! wait_vbl: wait for ISTNRM vblank-in (bit 3), clear it.  T = 1 on timeout
! (0.5 s of TMU0).  Clobbers r0-r5.
! ----------------------------------------------------------------------------
wait_vbl:
    li      r1, ISTNRM
    li      r2, TCNT0
    li      r4, 6250000
    mov.l   @r2, r3
wv_loop:
    mov.l   @r1, r0
    tst     #8, r0
    bf      wv_got
    mov.l   @r2, r0
    mov     r3, r5
    sub     r0, r5
    cmp/hi  r4, r5
    bf      wv_loop
    rts
    sett
wv_got:
    mov     #8, r0
    mov.l   r0, @r1
    rts
    clrt
    .pool
