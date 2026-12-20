! ============================================================================
! dclib/hw.s - hardware register addresses and colours (.equ only)
! Original work, MIT licence (illbleed-recomp, tools/dc_timing_probe).
! ============================================================================
    .equ FB,          0xA5000000   ! VRAM, 32-bit area (framebuffer at offset 0)
    .equ TMU_BASE,    0xFFD80000
    .equ TCNT0,       0xFFD8000C
    .equ CCR,         0xFF00001C
    .equ QACR0,       0xFF000038
    .equ ISTNRM,      0xA05F6900
    .equ PVR,         0xA05F8000
    .equ P2OFS,       0x20000000   ! P1 -> P2 alias
    .equ VO_BORDER,   0xA05F8040   ! border colour, RGB888
    .equ FB_R_CTRL,   0xA05F8044   ! bit 0 = framebuffer read enable
    .equ VO_CONTROL,  0xA05F80E8   ! bit 3 = blank
    .equ TEA,         0xFF00000C
    .equ EXPEVT,      0xFF000024
    .equ INTEVT,      0xFF000028

! Entry state on real hardware (Sega bootstrap 2 in IP.BIN, 0x8C00E000):
! PC = 0xAC010000 (P2), SR = 0x700000F0 (MD, RB, BL = 1, IMASK 15),
! VBR = 0x8C00F400 (zeroed RAM, no handler), r15 = 0x8C00F400,
! FPSCR = 0x00040000, CCR = 0 (both caches off), r0-r14 = 0.
! With BL = 1 any exception is a manual reset (back to the BIOS / menu).

    .equ C_WHITE,     0xFFFF
    .equ C_YELLOW,    0xFFE0
    .equ C_CYAN,      0x07FF
    .equ C_GREEN,     0x07E0
    .equ C_GREY,      0xC618
