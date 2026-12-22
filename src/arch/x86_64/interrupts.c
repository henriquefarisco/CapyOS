#include "arch/x86_64/apic.h"
#include "arch/x86_64/fault_classify.h"
#include "arch/x86_64/framebuffer_console.h"
#include "arch/x86_64/interrupts.h"
#include "arch/x86_64/irq_dispatch.h"
#include "arch/x86_64/panic.h"
#include "arch/x86_64/smp.h"
#include "kernel/process.h"
#include "kernel/scheduler.h"
#include "kernel/scheduler_work.h"
#include "memory/vmm.h"

#include <stddef.h>
#include <stdint.h>

#define DEBUGCON_PORT 0xE9
#define IDT_ENTRIES 256
#define PIC1_CMD 0x20
#define PIC1_DATA 0x21
#define PIC2_CMD 0xA0
#define PIC2_DATA 0xA1
#define PIC_EOI 0x20
#define KERNEL_CODE_SELECTOR 0x08
#define KERNEL_DATA_SELECTOR 0x10
#define IDT_GATE_INTERRUPT 0x8E

struct __attribute__((packed)) x64_gdt_entry {
  uint16_t limit_low;
  uint16_t base_low;
  uint8_t base_mid;
  uint8_t access;
  uint8_t granularity;
  uint8_t base_high;
};

struct __attribute__((packed)) x64_idt_entry {
  uint16_t offset_low;
  uint16_t selector;
  uint8_t ist;
  uint8_t type_attr;
  uint16_t offset_mid;
  uint32_t offset_high;
  uint32_t reserved;
};

struct __attribute__((packed)) x64_descriptor_ptr {
  uint16_t limit;
  uint64_t base;
};

struct x64_exception_frame {
  uint64_t r15;
  uint64_t r14;
  uint64_t r13;
  uint64_t r12;
  uint64_t r11;
  uint64_t r10;
  uint64_t r9;
  uint64_t r8;
  uint64_t rdi;
  uint64_t rsi;
  uint64_t rbp;
  uint64_t rdx;
  uint64_t rcx;
  uint64_t rbx;
  uint64_t rax;
  uint64_t vector;
  uint64_t error_code;
  uint64_t rip;
  uint64_t cs;
  uint64_t rflags;
};

extern void *x64_exception_stub_table[32];
extern void *x64_irq_stub_table[16];
extern void x64_unhandled_vector_stub(void);
extern void x64_apic_spurious_stub(void);
extern void x64_smp_ipi_stub(void);
extern void x64_smp_tlb_stub(void);
extern void x64_smp_work_timer_stub(void);

/* GDT layout (mirrors include/arch/x86_64/syscall_msr.h):
 *   0 (0x00) null
 *   1 (0x08) kernel code  - DPL 0
 *   2 (0x10) kernel data  - DPL 0
 *   3 (0x18) user data    - DPL 3 (RPL=3 -> 0x1B), required by SYSRET
 *   4 (0x20) user code    - DPL 3 (RPL=3 -> 0x23), required by SYSRET
 *
 * The user-mode descriptors are mandatory for SYSRET to land cleanly
 * in Ring 3; without them the CPU faults with #GP on SYSRET regardless
 * of what STAR contains. tests/test_syscall_msr.c locks both the
 * selector ordering and the DPL bits in the access bytes. */
/* M4 phase 8f.1: GDT grew from 5 to 7 slots to make room for the
 * 64-bit TSS descriptor, which is 16 bytes wide and occupies two
 * adjacent slots (5 and 6, selector 0x28). The kernel/user data and
 * code selectors are unchanged so SYSRET still lands cleanly in
 * Ring 3. tests/test_tss_layout.c locks the descriptor encoding;
 * tests/test_syscall_msr.c locks the kernel/user selector layout. */
static struct x64_gdt_entry g_gdt[7];
static struct x64_descriptor_ptr g_gdtr;
static struct x64_idt_entry g_idt[IDT_ENTRIES];
static struct x64_descriptor_ptr g_idtr;
static void (*g_irq_handlers[16])(void);
static void (*g_irq_after_eoi[16])(void);
static int g_platform_tables_active = 0;
static int g_platform_tables_bridge_active = 0;
static const char *g_platform_tables_status = "not-initialized";
static uint8_t g_master_mask = 0xFFu;
static uint8_t g_slave_mask = 0xFFu;

static const char *const g_exception_names[32] = {
    "#DE Divide Error",
    "#DB Debug",
    "NMI",
    "#BP Breakpoint",
    "#OF Overflow",
    "#BR Bound Range",
    "#UD Invalid Opcode",
    "#NM Device Not Available",
    "#DF Double Fault",
    "Coprocessor Segment Overrun",
    "#TS Invalid TSS",
    "#NP Segment Not Present",
    "#SS Stack Fault",
    "#GP General Protection",
    "#PF Page Fault",
    "Reserved",
    "#MF x87 Floating Point",
    "#AC Alignment Check",
    "#MC Machine Check",
    "#XM SIMD Floating Point",
    "#VE Virtualization",
    "#CP Control Protection",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "Reserved",
    "#HV Hypervisor Injection",
    "#VC VMM Communication",
    "#SX Security",
    "Reserved",
};

static inline void outb_local(uint16_t port, uint8_t value) {
  __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint64_t read_cr2_local(void) {
  uint64_t value = 0;
  __asm__ volatile("mov %%cr2, %0" : "=r"(value));
  return value;
}

void x64_interrupts_enable(void) { __asm__ volatile("sti" ::: "memory"); }

void x64_interrupts_disable(void) { __asm__ volatile("cli" ::: "memory"); }

static void diag_putc(char c) {
  if (c != '\r') {
    outb_local((uint16_t)DEBUGCON_PORT, (uint8_t)c);
  }
}

static void diag_write(const char *s) {
  if (!s) {
    return;
  }
  while (*s) {
    diag_putc(*s++);
  }
}

static void diag_hex64(uint64_t value) {
  static const char hex[] = "0123456789ABCDEF";
  for (int shift = 60; shift >= 0; shift -= 4) {
    diag_putc(hex[(value >> shift) & 0xFu]);
  }
}

static void diag_label_hex64(const char *label, uint64_t value) {
  diag_write(label);
  diag_hex64(value);
  diag_putc('\n');
}

static uint64_t interrupted_rsp_from_frame(
    const struct x64_exception_frame *frame) {
  if (!frame) {
    return 0;
  }
  /* Current boot/runtime faults arrive from CPL0, so the CPU frame ends at
   * RFLAGS and the interrupted RSP is immediately above it. */
  return (uint64_t)(uintptr_t)(&frame->rflags + 1);
}

static __attribute__((noreturn)) void diag_halt_forever(void) {
  __asm__ volatile("cli");
  for (;;) {
    __asm__ volatile("hlt");
  }
}

static void x64_gdt_set(int index, uint32_t base, uint32_t limit,
                        uint8_t access, uint8_t granularity) {
  struct x64_gdt_entry *entry = &g_gdt[index];
  entry->limit_low = (uint16_t)(limit & 0xFFFFu);
  entry->base_low = (uint16_t)(base & 0xFFFFu);
  entry->base_mid = (uint8_t)((base >> 16) & 0xFFu);
  entry->access = access;
  entry->granularity =
      (uint8_t)(((limit >> 16) & 0x0Fu) | (granularity & 0xF0u));
  entry->base_high = (uint8_t)((base >> 24) & 0xFFu);
}

static void x64_load_gdt(const struct x64_descriptor_ptr *gdtr) {
  /*
   * UEFI owns the selectors on entry. Install the kernel GDT, then reload CS
   * with a long-mode far return and normalize all data-segment caches.
   */
  __asm__ volatile(
      "lgdt (%0)\n\t"
      "pushq $0x08\n\t"
      "leaq 1f(%%rip), %%rax\n\t"
      "pushq %%rax\n\t"
      "lretq\n\t"
      "1:\n\t"
      "movw $0x10, %%ax\n\t"
      "movw %%ax, %%ds\n\t"
      "movw %%ax, %%es\n\t"
      "movw %%ax, %%ss\n\t"
      "xorw %%ax, %%ax\n\t"
      "movw %%ax, %%fs\n\t"
      "movw %%ax, %%gs\n\t"
      :
      : "r"(gdtr)
      : "rax", "memory", "cc");
}

static void x64_idt_set_gate(uint8_t vector, void (*handler)(void),
                             uint8_t type_attr) {
  uintptr_t address = (uintptr_t)handler;
  struct x64_idt_entry *entry = &g_idt[vector];
  entry->offset_low = (uint16_t)(address & 0xFFFFu);
  entry->selector = KERNEL_CODE_SELECTOR;
  entry->ist = 0;
  entry->type_attr = type_attr;
  entry->offset_mid = (uint16_t)((address >> 16) & 0xFFFFu);
  entry->offset_high = (uint32_t)((address >> 32) & 0xFFFFFFFFu);
  entry->reserved = 0;
}

__attribute__((optimize("O0"))) void gdt_init(void) {
  x64_gdt_set(0, 0, 0, 0, 0);
  x64_gdt_set(1, 0, 0, 0x9Au, 0x20u);
  x64_gdt_set(2, 0, 0, 0x92u, 0x00u);
  x64_gdt_set(3, 0, 0, 0xF2u, 0x00u);
  x64_gdt_set(4, 0, 0, 0xFAu, 0x20u);
  /* M4 phase 8f.1: slots 5 and 6 are reserved for the 64-bit TSS
   * descriptor that tss_init() will write later via the helper
   * x64_gdt_write_tss_descriptor(). Zero them up-front so an LTR
   * issued before tss_init() (which would be a kernel bug) faults
   * predictably with #TS instead of running off undefined memory. */
  x64_gdt_set(5, 0, 0, 0, 0);
  x64_gdt_set(6, 0, 0, 0, 0);

  g_gdtr.limit = (uint16_t)(sizeof(g_gdt) - 1u);
  g_gdtr.base = (uint64_t)(uintptr_t)&g_gdt[0];
  x64_load_gdt(&g_gdtr);
}

/* M4 phase 8f.1: tss_init() owns the encoding of the TSS descriptor
 * (it has the C struct layout in scope) but the static GDT lives in
 * this TU. This helper writes the two 8-byte halves into the
 * pre-reserved slots 5 and 6. The helper is the only writer of
 * those slots after the initial zero-out in gdt_init(). */
void x64_gdt_write_tss_descriptor(uint64_t low_bytes, uint64_t high_bytes) {
  uint64_t *raw = (uint64_t *)(void *)&g_gdt[5];
  raw[0] = low_bytes;
  raw[1] = high_bytes;
}

void x64_copy_kernel_gdt(uint64_t gdt[7]) {
  const uint8_t *source = (const uint8_t *)&g_gdt;
  uint8_t *target = (uint8_t *)gdt;
  for (size_t i = 0; i < sizeof(g_gdt); ++i) target[i] = source[i];
}

void x64_load_secondary_tables(uint64_t gdt[7]) {
  const struct x64_descriptor_ptr gdtr = {sizeof(g_gdt) - 1u, (uintptr_t)gdt};
  x64_load_gdt(&gdtr);
  __asm__ volatile("lidt %0" : : "m"(g_idtr) : "memory");
}

/* Keep the early descriptor-table path scalar. Auto-vectorized XMM moves here
 * can fault before the kernel has taken full control of CPU feature state. */
__attribute__((optimize("O0"))) void idt_install(void) {
  for (uint32_t i = 0; i < IDT_ENTRIES; ++i) {
    x64_idt_set_gate((uint8_t)i, x64_unhandled_vector_stub,
                     IDT_GATE_INTERRUPT);
  }

  for (uint32_t i = 0; i < 32; ++i) {
    x64_idt_set_gate((uint8_t)i,
                     (void (*)(void))(uintptr_t)x64_exception_stub_table[i],
                     IDT_GATE_INTERRUPT);
  }

  for (uint32_t i = 0; i < 16; ++i) {
    x64_idt_set_gate((uint8_t)(32u + i),
                     (void (*)(void))(uintptr_t)x64_irq_stub_table[i],
                     IDT_GATE_INTERRUPT);
  }

  /* Route #DF (Double Fault, vector 8) to IST1 so it always runs on the
   * dedicated known-good stack wired by tss_init(). The exception loop above
   * installed vector 8 with ist=0 (current stack); a fault that corrupts or
   * overflows the current kernel stack would then escalate #DF -> triple
   * fault -> silent CPU reset (the "reboots by itself" symptom). With IST1
   * the #DF handler runs and panic_with_regs() can render the fault. */
  g_idt[8].ist = 1u;
  x64_idt_set_gate(SMP_IPI_VECTOR, x64_smp_ipi_stub, IDT_GATE_INTERRUPT);
  x64_idt_set_gate(SMP_TLB_VECTOR, x64_smp_tlb_stub, IDT_GATE_INTERRUPT);
  x64_idt_set_gate(SMP_WORK_TIMER_VECTOR, x64_smp_work_timer_stub, IDT_GATE_INTERRUPT);
  x64_idt_set_gate(APIC_SPURIOUS_VECTOR, x64_apic_spurious_stub, IDT_GATE_INTERRUPT);

  g_idtr.limit = (uint16_t)(sizeof(g_idt) - 1u);
  g_idtr.base = (uint64_t)(uintptr_t)&g_idt[0];
  __asm__ volatile("lidt (%0)" : : "r"(&g_idtr) : "memory");
}

void irq_install_handler(int irq, void (*handler)(void)) {
  if (irq < 0 || irq >= 16) {
    return;
  }
  g_irq_handlers[irq] = handler;
  g_irq_after_eoi[irq] = NULL;
}

void x64_irq_set_after_eoi(int irq, void (*handler)(void)) {
  if (irq >= 0 && irq < 16) g_irq_after_eoi[irq] = handler;
}

void irq_uninstall_handler(int irq) {
  if (irq < 0 || irq >= 16) {
    return;
  }
  g_irq_handlers[irq] = NULL;
  g_irq_after_eoi[irq] = NULL;
}

void pic_remap(uint8_t master_offset, uint8_t slave_offset) {
  x64_interrupts_disable();
  outb_local(PIC1_CMD, 0x11u);
  outb_local(PIC2_CMD, 0x11u);
  outb_local(PIC1_DATA, master_offset);
  outb_local(PIC2_DATA, slave_offset);
  outb_local(PIC1_DATA, 0x04u);
  outb_local(PIC2_DATA, 0x02u);
  outb_local(PIC1_DATA, 0x01u);
  outb_local(PIC2_DATA, 0x01u);
  outb_local(PIC1_DATA, g_master_mask);
  outb_local(PIC2_DATA, g_slave_mask);
}

void pic_set_mask(uint8_t master_mask, uint8_t slave_mask) {
  g_master_mask = master_mask;
  g_slave_mask = slave_mask;
  outb_local(PIC1_DATA, master_mask);
  outb_local(PIC2_DATA, slave_mask);
}

void x64_irq_unmask(int irq) {
  if (irq < 0 || irq >= 16) {
    return;
  }
  if (irq < 8) {
    g_master_mask = (uint8_t)(g_master_mask & ~(uint8_t)(1u << irq));
  } else {
    g_slave_mask = (uint8_t)(g_slave_mask & ~(uint8_t)(1u << (irq - 8)));
    g_master_mask = (uint8_t)(g_master_mask & ~(uint8_t)(1u << 2));
  }
  pic_set_mask(g_master_mask, g_slave_mask);
}

void x64_irq_mask(int irq) {
  if (irq < 0 || irq >= 16) {
    return;
  }
  if (irq < 8) {
    g_master_mask = (uint8_t)(g_master_mask | (uint8_t)(1u << irq));
  } else {
    g_slave_mask = (uint8_t)(g_slave_mask | (uint8_t)(1u << (irq - 8)));
  }
  pic_set_mask(g_master_mask, g_slave_mask);
}

static void pic_send_eoi(uint64_t vector) {
  if (vector >= 40u && vector <= 47u) {
    outb_local(PIC2_CMD, PIC_EOI);
  }
  if (vector >= 32u && vector <= 47u) {
    outb_local(PIC1_CMD, PIC_EOI);
  }
}

__attribute__((optimize("O0"))) static void
report_fault(const struct x64_exception_frame *frame) {
  uint64_t vector = frame ? frame->vector : 0xFFFFFFFFFFFFFFFFULL;

  diag_write("\n[x64] Fatal fault\n");
  if (vector < 32u) {
    diag_write("[x64] Type: ");
    diag_write(g_exception_names[vector]);
    diag_putc('\n');
  } else if (vector >= 32u && vector <= 47u) {
    diag_write("[x64] Type: IRQ without handler\n");
  } else {
    diag_write("[x64] Type: unhandled interrupt vector\n");
  }

  diag_label_hex64("[x64] vector=0x", vector);
  if (frame) {
    uint64_t interrupted_rsp = interrupted_rsp_from_frame(frame);
    diag_label_hex64("[x64] err=0x", frame->error_code);
    diag_label_hex64("[x64] rip=0x", frame->rip);
    diag_label_hex64("[x64] cs=0x", frame->cs);
    diag_label_hex64("[x64] rflags=0x", frame->rflags);
    diag_label_hex64("[x64] rax=0x", frame->rax);
    diag_label_hex64("[x64] rbx=0x", frame->rbx);
    diag_label_hex64("[x64] rcx=0x", frame->rcx);
    diag_label_hex64("[x64] rdx=0x", frame->rdx);
    diag_label_hex64("[x64] rsi=0x", frame->rsi);
    diag_label_hex64("[x64] rdi=0x", frame->rdi);
    diag_label_hex64("[x64] rbp=0x", frame->rbp);
    diag_label_hex64("[x64] rsp=0x", interrupted_rsp);
    diag_label_hex64("[x64] r8 =0x", frame->r8);
    diag_label_hex64("[x64] r9 =0x", frame->r9);
    diag_label_hex64("[x64] r10=0x", frame->r10);
    diag_label_hex64("[x64] r11=0x", frame->r11);
    diag_label_hex64("[x64] r12=0x", frame->r12);
    diag_label_hex64("[x64] r13=0x", frame->r13);
    diag_label_hex64("[x64] r14=0x", frame->r14);
    diag_label_hex64("[x64] r15=0x", frame->r15);
    if (vector == 14u) {
      diag_label_hex64("[x64] cr2=0x", read_cr2_local());
    }
  }
}

/* Serialize diagnostic reporting so a fault inside the reporting path cannot
 * recursively consume the exception stack. The latch is global and atomic:
 * on SMP, only the first CPU emits a report. */
static volatile unsigned g_fault_report_active;

static int x64_fault_report_try_enter(void) {
  return __sync_lock_test_and_set(&g_fault_report_active, 1u) == 0u;
}

static void x64_fault_report_leave(void) {
  __sync_lock_release(&g_fault_report_active);
}

__attribute__((noreturn)) static void x64_fault_report_halt(void) {
  __asm__ volatile("cli");
  for (;;)
    __asm__ volatile("hlt");
}

__attribute__((optimize("O0"))) void
x64_exception_dispatch(struct x64_exception_frame *frame) {
  uint64_t vector = frame ? frame->vector : 0xFFFFFFFFFFFFFFFFULL;
  int vmm_recovery_refused = 0;

  if (vector == SMP_IPI_VECTOR) {
    smp_ipi_ack();
    return;
  }
  if (vector == SMP_TLB_VECTOR) {
    smp_tlb_shootdown_ack();
    return;
  }
  if (vector == SMP_WORK_TIMER_VECTOR) {
    apic_eoi();
    scheduler_work_tick();
    return;
  }

  if (vector >= 32u && vector <= 47u) {
    int irq = (int)(vector - 32u);
    void (*handler)(void) = g_irq_handlers[irq];
    x64_irq_dispatch_ordered(vector, handler, pic_send_eoi, g_irq_after_eoi[irq]);
    return;
  }

  /* Phase 4 fault isolation: a CPU exception (vector 0..31) from user
   * mode must kill the offending process and let the scheduler keep
   * going, instead of panicking the whole kernel. The classifier in
   * arch/x86_64/fault_classify.c is a pure function that owns this
   * decision and is locked by tests/test_fault_classify.c.
   *
   * Today the kill path is only taken once a real user process has
   * been launched (M4 phase 3.5 + 5). Until then `process_current()`
   * is NULL and we fall through to the existing panic path so kernel
   * bugs remain immediately visible. */
  if (frame && vector < 32u) {
    /* CR2 belongs to the CPU that took the fault. Capture it before the
     * exception frame can move to the BSP. */
    const uint64_t fault_address = vector == 14u ? read_cr2_local() : 0u;
    if ((frame->cs & 3u) == 3u) scheduler_work_return_user_to_bsp();
    struct arch_fault_info finfo = {
        .vector = vector,
        .error_code = frame->error_code,
        .cs = frame->cs,
        .rip = frame->rip,
        .cr2 = fault_address,
    };
    enum arch_fault_action action = arch_fault_classify(&finfo);

    /* Phase 7a: a recoverable fault (today only user-mode #PF on a
     * not-present page) is delegated to the VMM. If
     * `vmm_handle_page_fault` resolves the fault we IRET back into
     * user space and the instruction re-runs. If the VMM refuses
     * (returns non-zero) we fall through to the existing kill path
     * so the offending process is contained. */
    if (action == ARCH_FAULT_RECOVERABLE &&
        process_current() != NULL) {
      if (vmm_handle_page_fault(finfo.cr2, finfo.error_code) == 0) {
        scheduler_user_boundary();
        return;
      }
      vmm_recovery_refused = 1;
      action = ARCH_FAULT_KILL_PROCESS;
    }

    if (action == ARCH_FAULT_KILL_PROCESS &&
        process_current() != NULL) {
      if (!x64_fault_report_try_enter()) {
        x64_fault_report_halt();
      }
      if (vmm_recovery_refused) {
        diag_write("\n[x64] vmm_handle_page_fault refused recovery; "
                   "escalating to KILL_PROCESS\n");
      }
      diag_write("\n[x64] User-mode fault, killing offending process\n");
      diag_write("[x64] Type: ");
      diag_write(g_exception_names[vector]);
      diag_putc('\n');
      diag_label_hex64("[x64] vector=0x", vector);
      diag_label_hex64("[x64] err=0x", finfo.error_code);
      diag_label_hex64("[x64] cs=0x", finfo.cs);
      diag_label_hex64("[x64] rip=0x", finfo.rip);
      if (vector == 14u) {
        diag_label_hex64("[x64] cr2=0x", finfo.cr2);
      }
      /* POSIX-style exit code: high byte indicates death by signal,
       * low byte carries the vector. process_exit() is noreturn and
       * reschedules. */
      x64_fault_report_leave();
      process_exit(128 + (int)vector);
      /* Unreachable; defensive halt below if process_exit ever returns
       * (e.g. test environments). */
    }
  }

  if (!x64_fault_report_try_enter()) {
    x64_fault_report_halt();
  }

  report_fault(frame);

  /* Invoke structured panic handler for full dump + blue screen */
  if (frame) {
    struct panic_regs pregs;
    uint64_t interrupted_rsp = interrupted_rsp_from_frame(frame);
    pregs.rax = frame->rax; pregs.rbx = frame->rbx;
    pregs.rcx = frame->rcx; pregs.rdx = frame->rdx;
    pregs.rsi = frame->rsi; pregs.rdi = frame->rdi;
    pregs.rbp = frame->rbp;
    pregs.rsp = interrupted_rsp;
    pregs.r8 = frame->r8;   pregs.r9 = frame->r9;
    pregs.r10 = frame->r10; pregs.r11 = frame->r11;
    pregs.r12 = frame->r12; pregs.r13 = frame->r13;
    pregs.r14 = frame->r14; pregs.r15 = frame->r15;
    pregs.rip = frame->rip; pregs.rflags = frame->rflags;
    pregs.cr2 = (vector == 14u) ? read_cr2_local() : 0;
    pregs.cr3 = 0;
    __asm__ volatile("mov %%cr3, %0" : "=r"(pregs.cr3));
    pregs.cs = (uint16_t)frame->cs; pregs.ss = 0;
    pregs.error_code = (uint32_t)frame->error_code;
    pregs.vector = (uint32_t)vector;
    panic_with_regs(vector < 32u ? g_exception_names[vector] : "unhandled vector", &pregs);
  }
  diag_halt_forever();
}

void x64_platform_tables_init(int native_runtime_ready) {
  if (g_platform_tables_active) {
    return;
  }

  if (!native_runtime_ready) {
    if (!g_platform_tables_bridge_active) {
      g_platform_tables_status = "deferred-firmware-runtime";
    }
    return;
  }

  if (g_platform_tables_bridge_active) {
    g_platform_tables_active = 1;
    g_platform_tables_status = "native-descriptors-active";
    return;
  }

  x64_interrupts_disable();
  gdt_init();
  idt_install();
  pic_remap(0x20u, 0x28u);
  pic_set_mask(0xFFu, 0xFFu);
  g_platform_tables_active = 1;
  g_platform_tables_status = "native-descriptors-active";
}

int x64_platform_tables_active(void) { return g_platform_tables_active; }

int x64_platform_tables_prepare_bridge(void) {
  if (g_platform_tables_active || g_platform_tables_bridge_active) {
    return 0;
  }

  x64_interrupts_disable();
  gdt_init();
  idt_install();
  pic_remap(0x20u, 0x28u);
  pic_set_mask(0xFFu, 0xFFu);
  g_platform_tables_bridge_active = 1;
  g_platform_tables_status = "bridge-descriptors-active";
  return 1;
}

int x64_platform_tables_bridge_active(void) {
  return g_platform_tables_bridge_active;
}

const char *x64_platform_tables_status(void) { return g_platform_tables_status; }

void x64_interrupts_resume_pic(void) {
  if (!g_platform_tables_active && !g_platform_tables_bridge_active) {
    return;
  }
  uint8_t saved_master = g_master_mask;
  uint8_t saved_slave = g_slave_mask;
  pic_remap(0x20u, 0x28u);
  pic_set_mask(saved_master, saved_slave);
}
