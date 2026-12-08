/* Linker script for Zanop user programs (static ELF executables).
 *
 * The kernel's ELF loader maps PT_LOAD segments at their p_vaddr in the
 * process's own address space (ProcessVM::ELF_LOAD_BASE .. STACK_TOP), so
 * the executable is linked at a fixed base of 0x400000 with .text first,
 * .data/.bss after.
 */
ENTRY(_start)

SECTIONS
{
    . = 0x40000400000;   /* Memory::VMem::USER_BASE: L4 slot 8 (<<39) + 4 MiB */

    .text : { *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data : { *(.data .data.*) }
    .bss : { *(.bss .bss.*) *(COMMON) }

    /DISCARD/ : { *(.comment) *(.eh_frame) *(.note*) }
}
