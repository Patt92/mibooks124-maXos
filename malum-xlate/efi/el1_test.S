/* EL1 payload in the kernel's place: checks the contract malum_el2 gives XNU (PSCI CPU_ON through HVC, exact
 * affinities, counter rate) on all cores, then resets. EL2 prints the breadcrumbs (id, a0, a1):
 *   10 CurrentEL, CNTFRQ    11 MIDR, MPIDR    12 MMFR0, MMFR1    13 ISAR0, ISAR1
 *   100+n secondary n: MIDR, MMFR0            20 secondaries online, expected */
#include "../board.h"
#define HVC_BREADCRUMB 0x77770003
#define SHOW_SECONDS 60

.macro BREADCRUMB id, a0, a1
    ldr     x0, =HVC_BREADCRUMB
    mov     x1, \id
    mrs     x2, \a0
    mrs     x3, \a1
    hvc     #0
.endm

    .section .text.boot, "ax"
    .global _start
_start:
    mrs     x2, CurrentEL
    lsr     x2, x2, #2
    mrs     x3, cntfrq_el0
    mov     x1, #0x10
    ldr     x0, =HVC_BREADCRUMB
    hvc     #0
    BREADCRUMB #0x11, midr_el1, mpidr_el1
    BREADCRUMB #0x12, id_aa64mmfr0_el1, id_aa64mmfr1_el1
    BREADCRUMB #0x13, id_aa64isar0_el1, id_aa64isar1_el1

    mov     x19, #1                     /* core */
    mov     x20, #0                     /* cores online */
    adr     x21, online
1:  ldr     x0, =0xc4000003             /* PSCI CPU_ON(mpidr, entry, context) */
    lsl     x1, x19, #BOARD_AFF_SHIFT
    adr     x2, secondary
    mov     x3, x19
    hvc     #0
    cbnz    x0, 3f
    mrs     x22, cntfrq_el0             /* wait at most 2 s so output of two cores never mixes */
    lsl     x22, x22, #1
    isb
    mrs     x23, cntpct_el0
2:  ldr     x4, [x21, x19, lsl #3]
    cbnz    x4, 4f
    isb
    mrs     x5, cntpct_el0
    sub     x5, x5, x23
    cmp     x5, x22
    b.lo    2b
    b       3f
4:  add     x20, x20, #1
3:  add     x19, x19, #1
    cmp     x19, #BOARD_CORES
    b.lo    1b

    ldr     x0, =HVC_BREADCRUMB
    mov     x1, #0x20
    mov     x2, x20
    mov     x3, #(BOARD_CORES - 1)
    hvc     #0
    mrs     x22, cntfrq_el0
    mov     x4, #SHOW_SECONDS
    mul     x22, x22, x4
    isb
    mrs     x23, cntpct_el0
5:  isb
    mrs     x5, cntpct_el0
    sub     x5, x5, x23
    cmp     x5, x22
    b.lo    5b
    ldr     x0, =0x84000009             /* PSCI SYSTEM_RESET */
    hvc     #0
6:  wfe
    b       6b

secondary:                              /* x0 = context = core; no stack, MMU off */
    mov     x19, x0
    add     x1, x19, #0x100
    mrs     x2, midr_el1
    mrs     x3, id_aa64mmfr0_el1
    ldr     x0, =HVC_BREADCRUMB
    hvc     #0
    adr     x21, online
    mov     x4, #1
    str     x4, [x21, x19, lsl #3]
    dsb     sy
7:  wfe
    b       7b

    .ltorg
    .p2align 3
online:
    .space  8 * BOARD_CORES
