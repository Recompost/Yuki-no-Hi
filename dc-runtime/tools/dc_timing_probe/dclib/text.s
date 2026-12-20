! ============================================================================
! dclib/text.s - framebuffer text (font8x8 scaled to 12x16), number formatting, checksums
! Original work, MIT licence (illbleed-recomp, tools/dc_timing_probe).
! ============================================================================
! Needs: hw.s, macros.s, and from the program: .equ TEXT_X0 / TEXT_Y0 (pixel
! origin of the 40 x 25 character grid; 12 x 16 pixel cells, 480 x 400).
! Screen rows are 40 characters; the checksum used on screen is
! h = (h * 31 + c) & 0xFF over the row's bytes (see check_rows.py).
! linebuf is a 40-character + NUL scratch line; clear_line fills it with
! spaces, draw_line draws it.
! ----------------------------------------------------------------------------
! udiv64(r4 = hi, r5 = lo, r6 = d) -> r0 = quotient, r1 = remainder.
! Requires hi < d (quotient fits in 32 bits).
! ----------------------------------------------------------------------------
udiv64:
    mov     #32, r2
ud_loop:
    shll    r5
    rotcl   r4
    bt      ud_sub
    cmp/hs  r6, r4
    bf      ud_next
ud_sub:
    sub     r6, r4
    add     #1, r5
ud_next:
    dt      r2
    bf      ud_loop
    mov     r5, r0
    rts
    mov     r4, r1

! ----------------------------------------------------------------------------
! fmt_udec(r4 = value, r5 = width, r6 = decimals, r7 = dst) -> r0 = dst + width
! Right-aligned fixed point (value / 10^decimals), '#' fill on overflow.
! ----------------------------------------------------------------------------
fmt_udec:
    ENTER
    mov     r4, r8
    mov     r5, r9
    mov     r6, r10
    mov     r7, r11
    li      r12, digbuf
    mov     #0, r13
fu_div:
    mov     #0, r4
    mov     r8, r5
    mov     #10, r6
    CALL    udiv64
    mov     r0, r8
    add     #48, r1
    mov     r12, r0
    add     r13, r0
    mov.b   r1, @r0
    add     #1, r13
    tst     r8, r8
    bf      fu_div
    cmp/hi  r10, r13
    bf      fu_div
    mov     r13, r2
    tst     r10, r10
    bt      fu_total
    add     #1, r2
fu_total:
    cmp/hi  r9, r2
    bt      fu_overflow
    mov     r9, r3
    sub     r2, r3
    mov     #32, r1
fu_pad:
    tst     r3, r3
    bt      fu_dl
    mov.b   r1, @r11
    add     #1, r11
    bra     fu_pad
    add     #-1, r3
fu_dl:
    add     #-1, r13
    mov     r12, r0
    add     r13, r0
    mov.b   @r0, r1
    mov.b   r1, @r11
    add     #1, r11
    tst     r10, r10
    bt      fu_nodot
    cmp/eq  r10, r13
    bf      fu_nodot
    mov     #46, r1
    mov.b   r1, @r11
    add     #1, r11
fu_nodot:
    tst     r13, r13
    bf      fu_dl
    bra     fu_out
    nop
fu_overflow:
    mov     #35, r1
    mov     r9, r3
fu_ov:
    mov.b   r1, @r11
    dt      r3
    bf/s    fu_ov
    add     #1, r11
fu_out:
    mov     r11, r0
    LEAVE
    .pool

! fmt_hex(r4 = value, r5 = digits, r6 = dst) -> r0 = dst + digits (uppercase)
fmt_hex:
    mov     r6, r7
    add     r5, r7
    mov     r7, r1
    li      r3, hexdigits
fh_loop:
    mov     #15, r2
    and     r4, r2
    add     r3, r2
    mov.b   @r2, r2
    mov.b   r2, @-r1
    shlr2   r4
    shlr2   r4
    dt      r5
    bf      fh_loop
    rts
    mov     r7, r0

! cksum(r4 = buf, r5 = len) -> r0 = h, h = (h * 31 + c) & 0xFF over the bytes
cksum:
    mov     #0, r0
ck_loop:
    mov     r0, r1
    shll2   r1
    shll2   r1
    shll    r1
    sub     r0, r1
    mov.b   @r4+, r2
    extu.b  r2, r2
    add     r2, r1
    dt      r5
    bf/s    ck_loop
    extu.b  r1, r0
    rts
    nop

! copy_n(r4 = src, r5 = dst, r6 = n)
copy_n:
    mov.b   @r4+, r0
    mov.b   r0, @r5
    dt      r6
    bf/s    copy_n
    add     #1, r5
    rts
    nop

! clear_line: linebuf = 40 spaces + NUL
clear_line:
    li      r1, linebuf
    mov     #40, r2
    mov     #32, r0
cl_loop:
    mov.b   r0, @r1
    dt      r2
    bf/s    cl_loop
    add     #1, r1
    mov     #0, r0
    rts
    mov.b   r0, @r1
    .pool

! ----------------------------------------------------------------------------
! Text output.  draw_char(r4 = char, r5 = col, r6 = row, r7 = colour):
! 8x8 glyph scaled to 12x16 (columns 2,1,2,1,... pixels wide, rows doubled),
! black background.
! ----------------------------------------------------------------------------
.macro PIXW
    shlr    r3
    subc    r0, r0
    and     r7, r0
    mov.w   r0, @r2
    add     #2, r2
    mov.w   r0, @r2
    add     #2, r2
.endm
.macro PIXN
    shlr    r3
    subc    r0, r0
    and     r7, r0
    mov.w   r0, @r2
    add     #2, r2
.endm
.macro PIXROW
    PIXW
    PIXN
    PIXW
    PIXN
    PIXW
    PIXN
    PIXW
    PIXN
.endm

draw_char:
    mov.l   r8, @-r15
    li      r8, 1280
    li      r1, 1280 * 16
    mul.l   r6, r1
    sts     macl, r1
    mov     r5, r0
    add     r0, r0
    add     r5, r0
    shll2   r0
    shll    r0
    add     r0, r1
    li      r0, FB + TEXT_Y0 * 1280 + TEXT_X0 * 2
    add     r0, r1
    mov     r4, r0
    add     #-32, r0
    shll2   r0
    shll    r0
    li      r4, font8x8
    add     r0, r4
    mov     #8, r5
dc_row:
    mov.b   @r4+, r6
    mov     r6, r3
    mov     r1, r2
    PIXROW
    add     r8, r1
    mov     r6, r3
    mov     r1, r2
    PIXROW
    dt      r5
    bt      dc_done
    bra     dc_row
    add     r8, r1
dc_done:
    rts
    mov.l   @r15+, r8
    .pool

! draw_str(r4 = NUL-terminated string, r5 = col, r6 = row, r7 = colour)
draw_str:
    ENTER
    mov     r4, r8
    mov     r5, r9
    mov     r6, r10
    mov     r7, r11
ds_loop:
    mov.b   @r8+, r4
    extu.b  r4, r4
    tst     r4, r4
    bt      ds_done
    mov     r9, r5
    mov     r10, r6
    mov     r11, r7
    CALL    draw_char
    bra     ds_loop
    add     #1, r9
ds_done:
    LEAVE
    .pool

! draw_line(r4 = row, r5 = colour): draw linebuf at column 0
draw_line:
    sts.l   pr, @-r15
    mov     r4, r6
    mov     r5, r7
    li      r4, linebuf
    mov     #0, r5
    CALL    draw_str
    lds.l   @r15+, pr
    rts
    nop
    .pool

! clear_fb: whole 640x480 framebuffer to black
clear_fb:
    li      r1, FB
    li      r2, 640 * 480 * 2 // 4
    mov     #0, r0
cf_loop:
    mov.l   r0, @r1
    dt      r2
    bf/s    cf_loop
    add     #4, r1
    rts
    nop
    .pool


hexdigits:  .ascii "0123456789ABCDEF"
    .align 4
digbuf:     .space 16
linebuf:    .space 44

    .align 4
    .include "font8x8_basic.s"
