! ============================================================================
! dclib/macros.s - CALL / PUSH / POP / ENTER / LEAVE (r8-r14 + pr saved)
! Original work, MIT licence (illbleed-recomp, tools/dc_timing_probe).
! ============================================================================
.macro CALL fn
    li      r0, \fn
    jsr     @r0
    nop
.endm
.macro PUSH reg
    mov.l   \reg, @-r15
.endm
.macro POP reg
    mov.l   @r15+, \reg
.endm
.macro ENTER
    sts.l   pr, @-r15
    mov.l   r8, @-r15
    mov.l   r9, @-r15
    mov.l   r10, @-r15
    mov.l   r11, @-r15
    mov.l   r12, @-r15
    mov.l   r13, @-r15
    mov.l   r14, @-r15
.endm
.macro LEAVE
    mov.l   @r15+, r14
    mov.l   @r15+, r13
    mov.l   @r15+, r12
    mov.l   @r15+, r11
    mov.l   @r15+, r10
    mov.l   @r15+, r9
    mov.l   @r15+, r8
    lds.l   @r15+, pr
    rts
    nop
.endm

! DIAG_ENTRY: the first instructions of a test disc's 1ST_READ.BIN (see
! diag.s).  Border blue, display un-blanked, framebuffer read off, so on
! hardware the whole screen shows the border colour.  r0-r2, no stack.
.macro DIAG_ENTRY
    li      r1, VO_BORDER
    li      r0, 0x0000FF
    mov.l   r0, @r1
    li      r1, VO_CONTROL
    mov.l   @r1, r0
    li      r2, 0xFFFFFFF7
    and     r2, r0
    mov.l   r0, @r1
    li      r1, FB_R_CTRL
    mov.l   @r1, r0
    mov     #-2, r2
    and     r2, r0
    mov.l   r0, @r1
.endm

! CRASHPOINT n: trapa #0x20 if the program's CRASH_AT equals n (to check the
! exception screen in an emulator).  Clobbers r0.
.macro CRASHPOINT n
    li      r0, CRASH_AT
    cmp/eq  #\n, r0
    bf      crashpoint_skip_\@
    trapa   #0x20
crashpoint_skip_\@:
.endm
