/* malum_el2.S — entry, vectors and per-core stacks of the EL2 stage */
#include "board.h"
.section .text.boot, "ax"
.global _start
_start:
    mrs x10, mpidr_el1
    ubfx x10, x10, #8, #8
    cmp x10, #BOARD_CORES
    b.hs 0f

    /* Per-CPU 16 KiB EL2 stack below the stub, cpu n: BOARD_EL2_STACK_TOP - n * 16 KiB */
    ldr x0, =BOARD_EL2_STACK_TOP
    lsl x1, x10, #14
    sub sp, x0, x1

    /* Install EL2 vector table on EVERY CPU */
    adr x0, el2_vectors
    msr vbar_el2, x0
    isb

    cbz x10, 1f
    /* Secondary CPU: enter C secondary wait loop */
    mov x0, x10
    bl el2_secondary_main
0:  wfe
    b 0b

1:
    /* Zero .bss explicitly on CPU0 before entering C */
    adrp x0, __bss_start
    add  x0, x0, :lo12:__bss_start
    adrp x1, __bss_end
    add  x1, x1, :lo12:__bss_end
3:  cmp  x0, x1
    b.hs 4f
    stp  xzr, xzr, [x0], #16
    b    3b
4:
    bl el2_main
2:  wfe
    b 2b

.macro SAVE_REGS
    sub sp, sp, #272
    stp x0,  x1,  [sp, #0]
    stp x2,  x3,  [sp, #16]
    stp x4,  x5,  [sp, #32]
    stp x6,  x7,  [sp, #48]
    stp x8,  x9,  [sp, #64]
    stp x10, x11, [sp, #80]
    stp x12, x13, [sp, #96]
    stp x14, x15, [sp, #112]
    stp x16, x17, [sp, #128]
    stp x18, x19, [sp, #144]
    stp x20, x21, [sp, #160]
    stp x22, x23, [sp, #176]
    stp x24, x25, [sp, #192]
    stp x26, x27, [sp, #208]
    stp x28, x29, [sp, #224]
    mrs x0, elr_el2
    mrs x1, spsr_el2
    stp x30, x0,  [sp, #240]
    str x1,       [sp, #256]
.endm

.macro RESTORE_REGS
    ldr x1,       [sp, #256]
    ldp x30, x0,  [sp, #240]
    msr spsr_el2, x1
    msr elr_el2,  x0
    ldp x28, x29, [sp, #224]
    ldp x26, x27, [sp, #208]
    ldp x24, x25, [sp, #192]
    ldp x22, x23, [sp, #176]
    ldp x20, x21, [sp, #160]
    ldp x18, x19, [sp, #144]
    ldp x16, x17, [sp, #128]
    ldp x14, x15, [sp, #112]
    ldp x12, x13, [sp, #96]
    ldp x10, x11, [sp, #80]
    ldp x8,  x9,  [sp, #64]
    ldp x6,  x7,  [sp, #48]
    ldp x4,  x5,  [sp, #32]
    ldp x2,  x3,  [sp, #16]
    ldp x0,  x1,  [sp, #0]
    add sp, sp, #272
    eret
.endm

/* ARMv8 EL2 Vector Table — every slot strictly 1 instruction (<= 128 bytes) */
.balign 2048
.global el2_vectors
el2_vectors:
    /* Current EL SP0 (+0x000..+0x1ff) */
    .balign 128
    b el2_unhandled
    .balign 128
    b el2_unhandled
    .balign 128
    b el2_unhandled
    .balign 128
    b el2_unhandled
    /* Current EL SPx (+0x200..+0x3ff) */
    .balign 128
    b el2_unhandled
    .balign 128
    b el2_unhandled
    .balign 128
    b el2_unhandled
    .balign 128
    b el2_unhandled
    /* Lower EL AArch64 (+0x400..+0x5ff) */
    .balign 128
    b el2_sync_a64
    .balign 128
    b el2_irq_a64
    .balign 128
    b el2_unhandled
    .balign 128
    b el2_unhandled
    /* Lower EL AArch32 (+0x600..+0x7ff) */
    .balign 128
    b el2_unhandled
    .balign 128
    b el2_unhandled
    .balign 128
    b el2_unhandled
    .balign 128
    b el2_unhandled

el2_sync_a64:
    SAVE_REGS
    mov x0, sp
    bl el2_handle_sync
    RESTORE_REGS

el2_irq_a64:
    SAVE_REGS
    mov x0, sp
    bl el2_handle_irq
    RESTORE_REGS

el2_unhandled:
    SAVE_REGS
    mov x0, sp
    bl el2_handle_unhandled
3:  wfe
    b 3b

.global el2_secondary_trampoline
el2_secondary_trampoline:
    /* Entered directly at EL2 from PSCI_CPU_ON (x0 = cpu_id) */
    /* PSCI passes the zero-based context, not an MPIDR. Validate it before using a stack. */
    cbz x0, 9f
    cmp x0, #BOARD_CORES
    b.hs 9f
    mrs x10, mpidr_el1
    ubfx x10, x10, #8, #8
    cmp x10, x0
    b.ne 9f
    ldr x1, =BOARD_EL2_STACK_TOP
    lsl x2, x10, #14
    sub sp, x1, x2
    adr x1, el2_vectors
    msr vbar_el2, x1
    isb
    mov x0, x10
    bl el2_secondary_main
9:  wfe
    b 9b

.global enter_el1_kernel
enter_el1_kernel:
    /* x0 = entry_pa, x1 = x0_arg */
    msr elr_el2, x0
    mov x0, #0x3c5        /* EL1h, DAIF masked */
    msr spsr_el2, x0
    mov x0, x1
    mov x1, xzr
    mov x2, xzr
    mov x3, xzr
    isb
    eret

/* hv_run.h: runs the guest whose x0..x30 are at x0 until it traps. Returns 0 for an exception, 1 for an interrupt, 2 for an SError.
 * EL2's stack keeps what C expects to survive, and the pointer. */
.global hv_enter
hv_enter:
    stp x29, x30, [sp, #-112]!
    stp x19, x20, [sp, #16]
    stp x21, x22, [sp, #32]
    stp x23, x24, [sp, #48]
    stp x25, x26, [sp, #64]
    stp x27, x28, [sp, #80]
    str x0, [sp, #96]
    ldp x2, x3, [x0, #16]
    ldp x4, x5, [x0, #32]
    ldp x6, x7, [x0, #48]
    ldp x8, x9, [x0, #64]
    ldp x10, x11, [x0, #80]
    ldp x12, x13, [x0, #96]
    ldp x14, x15, [x0, #112]
    ldp x16, x17, [x0, #128]
    ldp x18, x19, [x0, #144]
    ldp x20, x21, [x0, #160]
    ldp x22, x23, [x0, #176]
    ldp x24, x25, [x0, #192]
    ldp x26, x27, [x0, #208]
    ldp x28, x29, [x0, #224]
    ldr x30, [x0, #240]
    ldp x0, x1, [x0]
    eret
    dsb nsh
    isb

hv_leave:
    ldr x0, [sp, #16 + 96]
    stp x2, x3, [x0, #16]
    stp x4, x5, [x0, #32]
    stp x6, x7, [x0, #48]
    stp x8, x9, [x0, #64]
    stp x10, x11, [x0, #80]
    stp x12, x13, [x0, #96]
    stp x14, x15, [x0, #112]
    stp x16, x17, [x0, #128]
    stp x18, x19, [x0, #144]
    stp x20, x21, [x0, #160]
    stp x22, x23, [x0, #176]
    stp x24, x25, [x0, #192]
    stp x26, x27, [x0, #208]
    stp x28, x29, [x0, #224]
    str x30, [x0, #240]
    ldp x2, x3, [sp], #16
    stp x2, x3, [x0]
    mov x0, x1
    ldp x19, x20, [sp, #16]
    ldp x21, x22, [sp, #32]
    ldp x23, x24, [sp, #48]
    ldp x25, x26, [sp, #64]
    ldp x27, x28, [sp, #80]
    ldp x29, x30, [sp], #112
    ret

/* hv_on_stack(a, b, c, function, stack): calls function(a, b, c) there. */
.global hv_on_stack
hv_on_stack:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov sp, x4
    blr x3
    mov sp, x29
    ldp x29, x30, [sp], #16
    ret

.macro HV_LEAVE kind
    .balign 128
    stp x0, x1, [sp, #-16]!
    mov x1, #\kind
    b hv_leave
.endm
.balign 2048
.global hv_vectors
hv_vectors:
    .rept 8 /* from EL2 itself: a bug. The console it reports to is not in EL2's map. */
    .balign 128
    str x0, [sp, #-16]!
    mrs x0, sctlr_el2
    bic x0, x0, #1
    bic x0, x0, #4
    msr sctlr_el2, x0
    isb
    ldr x0, [sp], #16
    b el2_unhandled
    .endr
    HV_LEAVE 0
    HV_LEAVE 1
    HV_LEAVE 1
    HV_LEAVE 2
    HV_LEAVE 0 /* AArch32, which no guest gets */
    HV_LEAVE 1
    HV_LEAVE 1
    HV_LEAVE 2

/* q0..q31, FPSR and FPCR to or from x0. */
.arch_extension fp
.arch_extension simd
.global hv_fp_save
hv_fp_save:
    .irp n, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31
    str q\n, [x0, #16 * \n]
    .endr
    mrs x1, fpsr
    mrs x2, fpcr
    str w1, [x0, #512]
    str w2, [x0, #516]
    ret
.global hv_fp_load
hv_fp_load:
    .irp n, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31
    ldr q\n, [x0, #16 * \n]
    .endr
    ldr w1, [x0, #512]
    ldr w2, [x0, #516]
    msr fpsr, x1
    msr fpcr, x2
    ret
