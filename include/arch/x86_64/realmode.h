#ifndef ARCH_X86_64_REALMODE_H
#define ARCH_X86_64_REALMODE_H

/* Data offsets in the copied real-mode trampoline page. */
#define REALMODE_GDT_OFF   0x200
#define REALMODE_GDTR_OFF  0x220
#define REALMODE_PM32_OFF  0x228
#define REALMODE_LM64_OFF  0x230
#define REALMODE_CR3_OFF   0x238
#define REALMODE_EFER_OFF  0x23C
#define REALMODE_ENTRY_OFF 0x240
#define REALMODE_ARG_OFF   0x248

#ifndef __ASSEMBLER__
#include <stdint.h>

/* The entry runs in long mode on the temporary low stack, with its argument
 * in RDI. It must switch stacks before the BSP may reuse the page. */
int x64_prepare_realmode_page(uint64_t physical, uint64_t cr3,
                              uintptr_t entry, uintptr_t argument);
#endif
#endif
