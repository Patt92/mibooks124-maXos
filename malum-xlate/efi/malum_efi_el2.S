/* void malum_enter_el2(entry, image, image_end): identity-mapped EL2, MMU on -> entry in EL2 with MMU and caches
 * off and E2H clear. The image is cleaned because this code runs from it across the MMU switch. */
    .text
    .global malum_enter_el2
    .p2align 2
malum_enter_el2:
    mrs     x3, ctr_el0
    ubfx    x3, x3, #16, #4             /* DminLine: log2(words) */
    mov     x4, #4
    lsl     x4, x4, x3
    sub     x5, x4, #1
    bic     x1, x1, x5
1:  dc      civac, x1
    add     x1, x1, x4
    cmp     x1, x2
    b.lo    1b
    dsb     sy

    mrs     x3, sctlr_el2
    mov     x4, #0x1005                 /* I, C, M */
    bic     x3, x3, x4
    msr     sctlr_el2, x3
    isb
    mov     x3, #0x80000000             /* HCR_EL2.RW only: leaves VHE (E2H, TGE) */
    msr     hcr_el2, x3
    isb
    /* Twice: Cortex-A76 erratum 1286807, as in slbounce tb_longjmp. */
    tlbi    alle2
    dsb     nsh
    tlbi    alle2
    dsb     nsh
    ic      iallu
    dsb     nsh
    isb

    br      x0
