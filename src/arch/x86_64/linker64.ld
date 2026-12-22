OUTPUT_FORMAT(elf64-x86-64)
OUTPUT_ARCH(i386:x86-64)
ENTRY(_start)

SECTIONS
{
    /* Carregar em 256M: a imagem em memoria inclui uma .bss grande
       (heap estatico + caches) e precisa de uma janela contigua de
       dezenas de MiB. Em QEMU/OVMF/Hyper-V, janelas baixas como 4M/64M
       podem cruzar regioes ocupadas pelo firmware no boot pelo disco. */
    . = 256M;
    PROVIDE(__kernel_image_start = .);

    .text : ALIGN(4K) {
        *(.text)
        KEEP(*(.text.ap_trampoline))
        *(.text.*)
        /* Fail closed if control flow ever falls through the end of executable
         * text. GNU ld emits the big-endian fill value 0x0F0B as repeated UD2. */
        . = ALIGN(4K);
    } = 0x0F0B

    .rodata : ALIGN(4K) {
        *(.rodata)
        *(.rodata.*)
    }

    .data : ALIGN(4K) {
        *(.data)
        *(.data.*)
    }

    .got : ALIGN(8) {
        *(.got)
        *(.got.*)
        *(.got.plt)
        *(.got.plt.*)
    }

    .bss (NOLOAD) : ALIGN(4K) {
        PROVIDE(__bss_start = .);
        *(.bss)
        *(.bss.*)
        *(COMMON)
        PROVIDE(__bss_end = .);
    }

    .bootstrap_stack (NOLOAD) : ALIGN(4K) {
        KEEP(*(.bootstrap_stack))
        KEEP(*(.bootstrap_stack.*))
    }
    . = ALIGN(4K);
    PROVIDE(__kernel_image_end = .);
}
