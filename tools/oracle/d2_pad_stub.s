! D2 (USA) pad stub for the Flycast oracle (tools/oracle/d2_flycast_drive.py).
! Original work, MIT licence (the repository's LICENSE); assembled with
! tools/dc_timing_probe/sh4asm.py.
!
! The game calls Shinobi's pdExecPeripheralServer through a literal-pool word
! (0x8C0A0FCA: jsr @r3, r3 = *0x8C0A10A4).  The driver points that word at
! this stub, which calls the server, then (with the mailbox enabled) writes
! port A's PDS_PERIPHERAL from a 256-entry table the driver fills ahead of
! time, so the game runs free between the driver's polls and still gets its
! pad on the exact call.  Defines: STUB (load address), MB (mailbox), SERVER,
! PER (pdgPeripheral[0]).
!
! Mailbox: +0 call counter (incremented first, so call n uses entry n & 255)
!          +4 enable   +8 the previous on bits   +0xC TMU0 count at the call
!          +0x10 table: 256 x {on u32; r u16, l u16; x1 s16, y1 s16}
        .org STUB
stub:
        sts.l   pr,@-r15
        mov.l   p_server,r1
        jsr     @r1
        nop
        mov     r0,r7           ! the server's result, given back
        mov.l   p_mb,r1
        mov.l   @r1,r2
        add     #1,r2
        mov.l   r2,@r1          ! the call counter
        mov.l   p_tcnt,r0
        mov.l   @r0,r0
        mov.l   r0,@(12,r1)     ! TMU0's count at this call (the driver's clock check)
        mov.l   @(4,r1),r0
        tst     r0,r0
        bt      done
        mov     r2,r0
        and     #255,r0
        shll2   r0
        mov     r0,r4
        add     r0,r4
        add     r0,r4           ! 12 x index
        mov     r1,r5
        add     #16,r5
        add     r4,r5           ! the entry
        mov.l   @r5,r2          ! on
        mov.l   @(8,r1),r3      ! previous on
        mov.l   p_per,r6
        mov.l   r2,@(8,r6)      ! on
        not     r2,r0
        mov.l   r0,@(12,r6)     ! off
        not     r3,r0
        and     r2,r0
        mov.l   r0,@(16,r6)     ! press = on & ~previous
        not     r2,r0
        and     r3,r0
        mov.l   r0,@(20,r6)     ! release = previous & ~on
        mov.l   @(4,r5),r0
        mov.l   r0,@(24,r6)     ! r, l
        mov.l   @(8,r5),r0
        mov.l   r0,@(28,r6)     ! x1, y1
        mov     #0,r0
        mov.l   r0,@(32,r6)     ! x2, y2
        mov.l   r2,@(8,r1)      ! previous = on
done:
        mov     r7,r0
        lds.l   @r15+,pr
        rts
        nop
        .align 4
p_server: .long SERVER
p_mb:     .long MB
p_per:    .long PER
p_tcnt:   .long 0xFFD8000C
