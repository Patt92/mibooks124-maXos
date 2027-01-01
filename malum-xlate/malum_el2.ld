/* Canonical linker script for malum_el2 (all boards and QEMU virt).
 * Separates RX (.text/.rodata) and RW (.data/.bss) PT_LOAD segments so ELF
 * output has zero RWX LOAD segments while keeping the flat binary compact.
 */
ENTRY(_start)

PHDRS
{
  text PT_LOAD FLAGS(5); /* PF_R | PF_X */
  data PT_LOAD FLAGS(6); /* PF_R | PF_W */
}

SECTIONS
{
  /* malum_pack.py passes --defsym=MALUM_EL2_BASE (EL2_PA of boards/<name>.py) and checks e_entry. */
  . = DEFINED(MALUM_EL2_BASE) ? MALUM_EL2_BASE : 0x40080000;

  .text : {
    *(.text.boot)
    *(.text*)
  } :text

  .rodata : ALIGN(16) {
    *(.rodata*)
  } :text

  . = ALIGN(4096); /* hv_run.h caches what comes before */
  __code_end = .;
  .data : {
    *(.data*)
  } :data

  .bss (NOLOAD) : ALIGN(16) {
    __bss_start = .;
    *(.bss*)
    *(COMMON)
    . = ALIGN(16);
    __bss_end = .;
  } :data

  /DISCARD/ : {
    *(.comment*)
    *(.eh_frame*)
    *(.note*)
    *(.ARM.attributes*)
  }
}
