# x86_64 ACPI S3 Suspend-to-RAM / Resume trampoline and state switch.
#
# The 16->32->64 wake trampoline is copied into a reserved page-aligned low
# physical page (`wake_phys` < 1 MiB) before entering S3. On resume, firmware
# jumps in 16-bit real mode to `wake_phys` (CS = wake_phys >> 4, IP = 0).

#define S3_TRAMP_DATA_OFF     0x200
#define S3_TRAMP_GDTR_OFF     0x220
#define S3_TRAMP_PM32_PTR_OFF 0x228
#define S3_TRAMP_LM64_PTR_OFF 0x230
#define S3_TRAMP_CR3_OFF      0x238
#define S3_TRAMP_EFER_OFF     0x23C
#define S3_TRAMP_RESUME_OFF   0x240
#define S3_TRAMP_STATE_OFF    0x248

#define ST_RBX            0x000
#define ST_RBP            0x008
#define ST_R12            0x010
#define ST_R13            0x018
#define ST_R14            0x020
#define ST_R15            0x028
#define ST_RSP            0x030
#define ST_RFLAGS         0x038
#define ST_RESUME_RIP     0x040
#define ST_CR0            0x048
#define ST_CR3            0x050
#define ST_CR4            0x058
#define ST_EFER           0x060
#define ST_STAR           0x068
#define ST_LSTAR          0x070
#define ST_FMASK          0x078
#define ST_FS_BASE        0x080
#define ST_GS_BASE        0x088
#define ST_KERNEL_GS_BASE 0x090
#define ST_GDTR           0x098
#define ST_GDTR_LIMIT     0x098
#define ST_GDTR_BASE      0x09A
#define ST_IDTR           0x0A2
#define ST_TSS_SEL        0x0AC
#define ST_FXSAVE         0x0B0

#define MSR_EFER          0xC0000080
#define MSR_STAR          0xC0000081
#define MSR_LSTAR         0xC0000082
#define MSR_FMASK         0xC0000084
#define MSR_FS_BASE       0xC0000100
#define MSR_GS_BASE       0xC0000101
#define MSR_KERNEL_GS     0xC0000102

.section .text
.global x64_s3_wake_trampoline_start
.global x64_s3_wake_pm32
.global x64_s3_wake_lm64
.global x64_s3_wake_trampoline_end
.global x64_s3_enter_asm
.global x64_s3_resume_64

.code16
x64_s3_wake_trampoline_start:
    cli
    cld
    movw %cs, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    movw $0x0FF0, %sp

    xorl %ebx, %ebx
    movw %ax, %bx
    shll $4, %ebx

    lgdtl S3_TRAMP_GDTR_OFF
    movl %cr0, %eax
    orl $1, %eax
    movl %eax, %cr0
    ljmpl *S3_TRAMP_PM32_PTR_OFF

.code32
x64_s3_wake_pm32:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss
    leal 0x0FF0(%ebx), %esp

    movl %cr4, %eax
    orl $(1 << 5), %eax
    movl %eax, %cr4

    movl S3_TRAMP_CR3_OFF(%ebx), %eax
    movl %eax, %cr3

    movl $MSR_EFER, %ecx
    rdmsr
    orl S3_TRAMP_EFER_OFF(%ebx), %eax
    wrmsr

    movl %cr0, %eax
    andl $~0x0C, %eax
    orl $0x80000003, %eax
    movl %eax, %cr0

    ljmpl *S3_TRAMP_LM64_PTR_OFF(%ebx)

.code64
x64_s3_wake_lm64:
    movl %ebx, %ebx
    movq S3_TRAMP_STATE_OFF(%rbx), %rdi
    movq S3_TRAMP_RESUME_OFF(%rbx), %rax
    jmp *%rax

x64_s3_wake_trampoline_end:

# int x64_s3_enter_asm(struct x64_s3_cpu_state *state, uint16_t pm1a_cnt,
#                      uint16_t pm1b_cnt, uint16_t pm1a_evt, uint16_t pm1b_evt,
#                      uint32_t slp_packed);
# SysV args:
#   %rdi = state
#   %rsi = pm1a_cnt
#   %rdx = pm1b_cnt
#   %rcx = pm1a_evt
#   %r8  = pm1b_evt
#   %r9  = slp_packed (bits[7:0]=slp_typa, bits[23:16]=slp_typb)
x64_s3_enter_asm:
    movq %rbx, ST_RBX(%rdi)
    movq %rbp, ST_RBP(%rdi)
    movq %r12, ST_R12(%rdi)
    movq %r13, ST_R13(%rdi)
    movq %r14, ST_R14(%rdi)
    movq %r15, ST_R15(%rdi)
    movq %rsp, ST_RSP(%rdi)
    pushfq
    popq %rax
    movq %rax, ST_RFLAGS(%rdi)

    leaq .Ls3_resumed(%rip), %rax
    movq %rax, ST_RESUME_RIP(%rdi)

    movq %cr0, %rax
    movq %rax, ST_CR0(%rdi)
    movq %cr3, %rax
    movq %rax, ST_CR3(%rdi)
    movq %cr4, %rax
    movq %rax, ST_CR4(%rdi)

    sgdt ST_GDTR(%rdi)
    sidt ST_IDTR(%rdi)
    strw ST_TSS_SEL(%rdi)
    fxsave64 ST_FXSAVE(%rdi)

    movq %rcx, %r10
    movq %rdx, %r11

    movl $MSR_EFER, %ecx
    rdmsr
    shlq $32, %rdx
    orq %rdx, %rax
    movq %rax, ST_EFER(%rdi)

    movl $MSR_STAR, %ecx
    rdmsr
    shlq $32, %rdx
    orq %rdx, %rax
    movq %rax, ST_STAR(%rdi)

    movl $MSR_LSTAR, %ecx
    rdmsr
    shlq $32, %rdx
    orq %rdx, %rax
    movq %rax, ST_LSTAR(%rdi)

    movl $MSR_FMASK, %ecx
    rdmsr
    shlq $32, %rdx
    orq %rdx, %rax
    movq %rax, ST_FMASK(%rdi)

    movl $MSR_FS_BASE, %ecx
    rdmsr
    shlq $32, %rdx
    orq %rdx, %rax
    movq %rax, ST_FS_BASE(%rdi)

    movl $MSR_GS_BASE, %ecx
    rdmsr
    shlq $32, %rdx
    orq %rdx, %rax
    movq %rax, ST_GS_BASE(%rdi)

    movl $MSR_KERNEL_GS, %ecx
    rdmsr
    shlq $32, %rdx
    orq %rdx, %rax
    movq %rax, ST_KERNEL_GS_BASE(%rdi)

    wbinvd

    # Clear WAK_STS (bit 15) in PM1a_STS / PM1b_STS if present.
    testw %r10w, %r10w
    jz .Lskip_pm1a_clr
    movw %r10w, %dx
    movw $0x8000, %ax
    outw %ax, %dx
.Lskip_pm1a_clr:
    testw %r8w, %r8w
    jz .Lskip_pm1b_clr
    movw %r8w, %dx
    movw $0x8000, %ax
    outw %ax, %dx
.Lskip_pm1b_clr:

    # Write PM1a_CNT = ((slp_typa & 7) << 10) | SLP_EN (0x2000).
    movl %r9d, %eax
    andl $7, %eax
    shll $10, %eax
    orl $0x2000, %eax
    movw %si, %dx
    outw %ax, %dx

    # Write PM1b_CNT if present.
    testw %r11w, %r11w
    jz .Lwait_s3
    movl %r9d, %eax
    shrl $16, %eax
    andl $7, %eax
    shll $10, %eax
    orl $0x2000, %eax
    movw %r11w, %dx
    outw %ax, %dx

.Lwait_s3:
    movl $2000000, %ecx
.Lwait_s3_loop:
    testw %r10w, %r10w
    jz .Lwait_pause
    movw %r10w, %dx
    inw %dx, %ax
    testw $0x8000, %ax
    jnz .Ls3_resumed
.Lwait_pause:
    pause
    decl %ecx
    jnz .Lwait_s3_loop

    movq $-1, %rax
    ret

.Ls3_resumed:
    xorl %eax, %eax
    ret

x64_s3_resume_64:
    cli
    cld

    movq ST_CR4(%rdi), %rax
    movq %rax, %cr4
    movq ST_CR0(%rdi), %rax
    movq %rax, %cr0

    lgdt ST_GDTR(%rdi)
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss
    xorl %eax, %eax
    movw %ax, %fs
    movw %ax, %gs

    pushq $0x08
    leaq .Lcs_reloaded(%rip), %rax
    pushq %rax
    lretq
.Lcs_reloaded:

    # Clear TSS busy bit (bit 41) before reloading TR via LTR.
    movzwq ST_TSS_SEL(%rdi), %rax
    testq %rax, %rax
    jz .Lskip_ltr
    andq $0xFFF8, %rax
    movzwq ST_GDTR_LIMIT(%rdi), %rcx
    leaq 15(%rax), %rdx
    cmpq %rcx, %rdx
    ja .Lskip_ltr
    addq ST_GDTR_BASE(%rdi), %rax
    movq $~(1 << 41), %rcx
    andq %rcx, (%rax)
    movw ST_TSS_SEL(%rdi), %ax
    ltr %ax
.Lskip_ltr:

    # Restore MSRs after FS/GS reload so FS_BASE/GS_BASE are preserved.
    movq ST_EFER(%rdi), %rax
    movq %rax, %rdx
    shrq $32, %rdx
    movl $MSR_EFER, %ecx
    wrmsr

    movq ST_STAR(%rdi), %rax
    movq %rax, %rdx
    shrq $32, %rdx
    movl $MSR_STAR, %ecx
    wrmsr

    movq ST_LSTAR(%rdi), %rax
    movq %rax, %rdx
    shrq $32, %rdx
    movl $MSR_LSTAR, %ecx
    wrmsr

    movq ST_FMASK(%rdi), %rax
    movq %rax, %rdx
    shrq $32, %rdx
    movl $MSR_FMASK, %ecx
    wrmsr

    movq ST_FS_BASE(%rdi), %rax
    movq %rax, %rdx
    shrq $32, %rdx
    movl $MSR_FS_BASE, %ecx
    wrmsr

    movq ST_GS_BASE(%rdi), %rax
    movq %rax, %rdx
    shrq $32, %rdx
    movl $MSR_GS_BASE, %ecx
    wrmsr

    movq ST_KERNEL_GS_BASE(%rdi), %rax
    movq %rax, %rdx
    shrq $32, %rdx
    movl $MSR_KERNEL_GS, %ecx
    wrmsr

    lidt ST_IDTR(%rdi)
    fxrstor64 ST_FXSAVE(%rdi)

    movq ST_RBX(%rdi), %rbx
    movq ST_RBP(%rdi), %rbp
    movq ST_R12(%rdi), %r12
    movq ST_R13(%rdi), %r13
    movq ST_R14(%rdi), %r14
    movq ST_R15(%rdi), %r15
    movq ST_RSP(%rdi), %rsp

    movq ST_RFLAGS(%rdi), %rax
    andq $~0x200, %rax
    pushq %rax
    popfq

    movq ST_RESUME_RIP(%rdi), %rax
    jmp *%rax

.section .note.GNU-stack,"",@progbits
