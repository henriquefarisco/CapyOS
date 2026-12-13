#include "arch/x86_64/ap_boot.h"
#include "arch/x86_64/smp.h"

.section .text
.code64
.global x64_ap_entry
.type x64_ap_entry, @function
.extern x64_ap_main

# The immutable boot slots are in RDI. Select one by hardware APIC ID
# without using the shared low stack, even if a SIPI arrives late.
x64_ap_entry:
    xorl %eax, %eax
    xorl %ecx, %ecx
    cpuid
    movl %eax, %esi
    cmpl $0x1f, %esi
    jb .Lleaf_0b
    movl $0x1f, %eax
    xorl %ecx, %ecx
    cpuid
    testw %bx, %bx
    jnz .Lfind_slot
.Lleaf_0b:
    cmpl $0x0b, %esi
    jb .Lextended_id
    movl $0x0b, %eax
    xorl %ecx, %ecx
    cpuid
    testw %bx, %bx
    jnz .Lfind_slot
.Lextended_id:
    movl $0x80000000, %eax
    xorl %ecx, %ecx
    cpuid
    cmpl $0x8000001e, %eax
    jb .Llegacy_id
    movl $0x80000001, %eax
    xorl %ecx, %ecx
    cpuid
    testl $(1 << 22), %ecx
    jz .Llegacy_id
    movl $0x8000001e, %eax
    xorl %ecx, %ecx
    cpuid
    movl %eax, %edx
    jmp .Lfind_slot
.Llegacy_id:
    movl $1, %eax
    xorl %ecx, %ecx
    cpuid
    movl %ebx, %edx
    shrl $24, %edx
.Lfind_slot:
    movl $SMP_MAX_CPUS, %ecx
.Lslot:
    cmpl %edx, AP_BOOT_APIC_ID(%rdi)
    je .Lslot_found
    addq $AP_BOOT_SLOT_SIZE, %rdi
    loop .Lslot
    jmp .Lpark
.Lslot_found:
    movq AP_BOOT_STACK_TOP(%rdi), %rax
    testq %rax, %rax
    jz .Lpark
    movq %rax, %rsp
    movl AP_BOOT_CPU_INDEX(%rdi), %edi
    movq %cr0, %rax
    orq $(1 << 16), %rax  # WP: honor supervisor read-only mappings
    movq %rax, %cr0
    movq %cr4, %rax
    andq $~(1 << 16), %rax  # GS base is reserved for the per-CPU area
    orq $((1 << 9) | (1 << 10)), %rax  # OSFXSR and OSXMMEXCPT
    movq %rax, %cr4
    fninit
    ldmxcsr .Ldefault_mxcsr(%rip)

    andq $-16, %rsp
    call x64_ap_main
.Lpark:
    cli
    hlt
    jmp .Lpark
.size x64_ap_entry, .-x64_ap_entry

.section .rodata
.balign 4
.Ldefault_mxcsr: .long 0x1f80

.section .note.GNU-stack,"",@progbits
