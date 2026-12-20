! ============================================================================
! dclib/qr.s - QR Code encoder (byte mode, one fixed version / ECC level /
! mask) and a scaled framebuffer renderer for test discs
! Original work, MIT licence (illbleed-recomp, tools/dc_timing_probe).  The
! QR algorithm follows Project Nayuki's QR Code generator library (MIT); see
! qrgen.py and THIRD_PARTY_NOTICES.md.
! ============================================================================
! Needs: hw.s, macros.s, and what qrgen.py writes: qr_tables.s (QR_SIZE,
! QR_NDATA, QR_ECC, QR_NBLK, QR_TOTAL, QR_CCBITS, QR_CAP; include before
! .org) and qr_tables_data.s (qr_t_blocks / _order / _pos / _glog / _exp /
! _log / _base; include in the data area).  Everything that depends only on the version, level and
! mask (function patterns, format / version bits, the module and mask bit of
! every codeword bit, the interleaving order, the generator polynomial) is in
! those tables; the console builds the data codewords, divides each block by
! the generator polynomial in GF(256) and drops the bits into the matrix.
!
! qr_encode(r4 = bytes, r5 = length): qr_mat = QR_SIZE x QR_SIZE bytes
!   (1 = dark).  A length over QR_CAP is cut to QR_CAP (qr_cut = 1).
! qr_draw(r4 = x, r5 = y, r6 = scale): draws qr_mat with its 4-module quiet
!   zone at pixel (x, y) of the 640x480 RGB565 framebuffer, black on white;
!   (QR_SIZE + 8) x scale pixels square.
! qr_rect(r4 = x, r5 = y, r6 = w, r7 = h, r3 = colour): leaf, r0-r2, r5-r7.
! ----------------------------------------------------------------------------

! qr_put(r4 = value, r5 = bits > 0): append the bits MSB first at bit
! position r10 of qr_cw (r10 advances).  Leaf: r0-r3, r5.
qr_put:
qp_loop:
    add     #-1, r5
    mov     r5, r1
    neg     r1, r1
    mov     r4, r0
    shld    r1, r0              ! r0 = value >> r5
    tst     #1, r0
    bt      qp_skip
    mov     r10, r1
    shlr2   r1
    shlr    r1
    li      r2, qr_cw
    add     r2, r1              ! byte
    mov     r10, r0
    and     #7, r0
    neg     r0, r0
    li      r2, 0x80
    shld    r0, r2              ! 0x80 >> (bit & 7)
    mov.b   @r1, r3
    or      r2, r3
    mov.b   r3, @r1
qp_skip:
    tst     r5, r5
    bf/s    qp_loop
    add     #1, r10
    rts
    nop
    .pool

qr_encode:
    ENTER
    mov     r4, r8
    mov     r5, r9
    li      r1, qr_cut
    mov     #0, r0
    mov.l   r0, @r1
    li      r0, QR_CAP
    cmp/hi  r0, r9
    bf      qe_len
    mov     r0, r9
    li      r1, qr_cut
    mov     #1, r0
    mov.l   r0, @r1
qe_len:
    li      r1, qr_cw           ! clear data + ECC
    li      r2, QR_TOTAL
    mov     #0, r0
qe_z:
    mov.b   r0, @r1
    dt      r2
    bf/s    qe_z
    add     #1, r1
    mov     #0, r10             ! bit position
    mov     #4, r4              ! byte mode
    mov     #4, r5
    CALL    qr_put
    mov     r9, r4
    li      r5, QR_CCBITS
    CALL    qr_put
    mov     r9, r11
    mov     r8, r12
    tst     r11, r11
    bt      qe_term
qe_b:
    mov.b   @r12+, r4
    extu.b  r4, r4
    mov     #8, r5
    CALL    qr_put
    dt      r11
    bf      qe_b
qe_term:
    li      r1, QR_NDATA * 8    ! terminator: up to 4 zero bits
    sub     r10, r1
    mov     #4, r0
    cmp/hi  r0, r1
    bf      qe_t1
    mov     r0, r1
qe_t1:
    add     r1, r10
    add     #7, r10             ! to a byte boundary
    shlr2   r10
    shlr    r10
    li      r1, qr_cw
    add     r10, r1
    li      r2, QR_NDATA
    sub     r10, r2             ! pad bytes
    li      r3, 0xEC
    li      r4, 0xEC ^ 0x11
qe_pad:
    tst     r2, r2
    bt      qe_ecc
    mov.b   r3, @r1
    add     #1, r1
    xor     r4, r3
    bra     qe_pad
    add     #-1, r2
qe_ecc:
    li      r12, qr_t_blocks
    li      r13, qr_cw + QR_NDATA   ! remainder of block 0
    li      r11, QR_NBLK
qe_blk:
    mov.w   @r12+, r0
    extu.w  r0, r0
    li      r14, qr_cw
    add     r0, r14             ! data
    mov.w   @r12+, r8
    extu.w  r8, r8              ! data length
qe_db:
    mov.b   @r14+, r5
    extu.b  r5, r5
    mov.b   @r13, r1
    extu.b  r1, r1
    xor     r1, r5              ! factor
    mov     r13, r1             ! remainder <<= 8 bits (one byte)
    li      r2, QR_ECC - 1
qe_sh:
    mov     r1, r3
    add     #1, r3
    mov.b   @r3, r3
    mov.b   r3, @r1
    dt      r2
    bf/s    qe_sh
    add     #1, r1
    mov     #0, r3
    mov.b   r3, @r1
    tst     r5, r5
    bt      qe_dnext
    li      r1, qr_t_log
    add     r5, r1
    mov.b   @r1, r6
    extu.b  r6, r6              ! log(factor)
    li      r7, qr_t_exp
    li      r1, qr_t_glog
    mov     r13, r2
    li      r3, QR_ECC
qe_mul:
    mov.b   @r1+, r0
    extu.b  r0, r0
    add     r6, r0
    mov.b   @(r0,r7), r0        ! exp[log(g) + log(factor)] (table of 512)
    mov.b   @r2, r4
    xor     r0, r4
    mov.b   r4, @r2
    dt      r3
    bf/s    qe_mul
    add     #1, r2
qe_dnext:
    dt      r8
    bf      qe_db
    li      r0, QR_ECC
    add     r0, r13
    dt      r11
    bf      qe_blk
    ! matrix: the base (function patterns, format and version bits, masked
    ! remainder bits), then every codeword bit in interleaved order
    li      r1, qr_t_base
    li      r2, qr_mat
    li      r3, QR_SIZE * QR_SIZE
qe_cp:
    mov.b   @r1+, r0
    mov.b   r0, @r2
    dt      r3
    bf/s    qe_cp
    add     #1, r2
    li      r8, qr_t_order
    li      r9, qr_t_pos
    li      r10, qr_mat
    li      r11, qr_cw
    li      r12, QR_TOTAL
    li      r6, 0x7FFF
qe_pl:
    mov.w   @r8+, r0
    extu.w  r0, r0
    mov.b   @(r0,r11), r1
    shll16  r1
    shll8   r1                  ! codeword bit 7 at bit 31
    mov     #8, r2
qe_pb:
    mov.w   @r9+, r3
    shll    r1
    movt    r4                  ! data bit
    mov     r3, r0
    shll16  r0
    shll    r0
    movt    r5                  ! mask bit (bit 15 of the position)
    xor     r5, r4
    mov     r3, r0
    and     r6, r0
    mov.b   r4, @(r0,r10)
    dt      r2
    bf      qe_pb
    dt      r12
    bf      qe_pl
    LEAVE
    .pool

! qr_rect(r4 = x, r5 = y, r6 = w, r7 = h, r3 = colour)
qr_rect:
    li      r0, 1280
    mul.l   r0, r5
    sts     macl, r1
    li      r0, FB
    add     r0, r1
    add     r4, r1
    add     r4, r1
    li      r0, 1280
qr_ry:
    mov     r1, r2
    mov     r6, r5
qr_rx:
    mov.w   r3, @r2
    dt      r5
    bf/s    qr_rx
    add     #2, r2
    dt      r7
    bf/s    qr_ry
    add     r0, r1
    rts
    nop
    .pool

qr_draw:
    ENTER
    mov     r4, r8
    mov     r5, r9
    mov     r6, r10
    li      r0, QR_SIZE + 8
    mul.l   r10, r0
    sts     macl, r11
    mov     r8, r4
    mov     r9, r5
    mov     r11, r6
    mov     r11, r7
    li      r3, 0xFFFF
    CALL    qr_rect
    li      r14, qr_mat
    mov     #0, r12             ! module row
qd_y:
    mov     #0, r13             ! module column
qd_x:
    mov.b   @r14+, r0
    tst     r0, r0
    bt      qd_next
    mov     r13, r4
    add     #4, r4
    mul.l   r10, r4
    sts     macl, r4
    add     r8, r4
    mov     r12, r5
    add     #4, r5
    mul.l   r10, r5
    sts     macl, r5
    add     r9, r5
    mov     r10, r6
    mov     r10, r7
    mov     #0, r3
    CALL    qr_rect
qd_next:
    add     #1, r13
    li      r0, QR_SIZE
    cmp/eq  r0, r13
    bf      qd_x
    add     #1, r12
    cmp/eq  r0, r12
    bf      qd_y
    LEAVE
    .pool

    .align 4
qr_cut:     .long 0
qr_cw:      .space QR_TOTAL
    .align 4
qr_mat:     .space QR_SIZE * QR_SIZE
    .align 4
