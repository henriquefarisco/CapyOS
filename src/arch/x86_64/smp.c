#include "arch/x86_64/smp.h"
#include "arch/x86_64/ap_boot.h"
#include "arch/x86_64/apic.h"
#include "arch/x86_64/cpu_local.h"
#include "arch/x86_64/interrupts.h"
#include "arch/x86_64/realmode.h"
#include "arch/x86_64/timebase.h"
#include "arch/x86_64/tss.h"
#include "boot/handoff.h"
#include "drivers/acpi/acpi_s3.h"
#include "drivers/acpi/acpi_tables.h"
#include "drivers/serial/serial_com1.h"
#include "kernel/scheduler_work.h"
#include "memory/vmm.h"
#include "kernel/spinlock.h"
#include <stddef.h>

#define AP_STACK_BYTES 16384u
#define AP_BOOT_TIMEOUT_US 100000u
#define AP_TSS_SELECTOR 0x28u

struct ap_boot_slot {
  uint32_t apic_id, cpu_index;
  uint64_t stack_top;
};

_Static_assert(sizeof(struct ap_boot_slot) == AP_BOOT_SLOT_SIZE, "slot size");
_Static_assert(offsetof(struct ap_boot_slot, apic_id) == AP_BOOT_APIC_ID, "APIC ID");
_Static_assert(offsetof(struct ap_boot_slot, cpu_index) == AP_BOOT_CPU_INDEX, "CPU index");
_Static_assert(offsetof(struct ap_boot_slot, stack_top) == AP_BOOT_STACK_TOP, "AP stack");
_Static_assert(SMP_MAX_CPUS == ACPI_MADT_MAX_CPUS, "MADT capacity");

struct __attribute__((aligned(16))) ap_context {
  uint8_t stack[AP_STACK_BYTES];
  uint8_t df_stack[AP_STACK_BYTES];
  uint64_t gdt[7];
  struct tss tss;
  struct cpu_local local;
};

extern void x64_ap_entry(void);
extern void syscall_init_msr(void);
static struct smp_info topology = {
    .cpu_count = 1, .online_count = 1,
    .cpus = {{.state = CPU_STATE_ONLINE, .is_bsp = 1}}};
static struct ap_context contexts[SMP_MAX_CPUS - 1];
static struct ap_boot_slot slots[SMP_MAX_CPUS];
static uint64_t trampoline;
static uint64_t lapic_address;
static int need_x2apic;
static int madt_valid;

/* The BSP owns topology and logging. APs use their own descriptor tables and
 * never enter the BSP scheduler. READY publishes completed CPU-local setup;
 * ACKED proves the AP received and returned from the boot IPI handler.
 * A retired AP cannot rejoin after a timeout, even if its SIPI arrived late. */
enum ap_start_state { AP_INACTIVE, AP_STARTING, AP_READY, AP_IPI_RECEIVED, AP_ACKED };
static unsigned ap_start_state[SMP_MAX_CPUS];

static int wait_for(uint32_t index, unsigned state, uint64_t timeout) {
  const uint64_t start = x64_timebase_now_us();
  do {
    if (__atomic_load_n(&ap_start_state[index], __ATOMIC_ACQUIRE) == state)
      return 0;
    __asm__ volatile("pause");
  } while (x64_timebase_now_us() - start < timeout);
  return -1;
}

void x64_ap_main(uint32_t index) {
  struct ap_context *ap = &contexts[index - 1];
  if (__atomic_load_n(&ap_start_state[index], __ATOMIC_ACQUIRE) == AP_STARTING) {
    uint64_t stack_top = slots[index].stack_top;
    /* INIT may have reset TR and the busy bit remains in the memory GDT. */
    uint64_t base = (uintptr_t)&ap->tss;
    ap->gdt[5] = tss_descriptor_low(base, sizeof(ap->tss) - 1u, 0);
    ap->gdt[6] = tss_descriptor_high(base);
    x64_load_secondary_tables(ap->gdt);
    __asm__ volatile("ltr %w0" : : "r"((uint16_t)AP_TSS_SELECTOR) : "memory");
    cpu_local_init_secondary(&ap->local, stack_top, index, &ap->tss);
    syscall_init_msr();
    if (apic_init_secondary() == 0 && apic_id() == slots[index].apic_id) {
      unsigned expected = AP_STARTING;
      if (__atomic_compare_exchange_n(&ap_start_state[index], &expected, AP_READY,
                                      0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
        for (;;) {
          /* Check with IRQs masked so this wakeup cannot land between the
           * state read and HLT. STI's interrupt shadow covers HLT itself. */
          __asm__ volatile("cli" ::: "memory");
          expected = AP_IPI_RECEIVED;
          if (__atomic_compare_exchange_n(&ap_start_state[index], &expected,
                                          AP_ACKED, 0, __ATOMIC_RELEASE,
                                          __ATOMIC_RELAXED))
            scheduler_work_secondary(index);
          __asm__ volatile("sti; hlt" ::: "memory");
        }
      }
    }
  }
  for (;;) __asm__ volatile("cli; hlt" ::: "memory");
}

int smp_wake_cpu(unsigned cpu) {
  return cpu && cpu < topology.cpu_count
      ? apic_send_fixed(slots[cpu].apic_id, SMP_IPI_VECTOR) : -1;
}

void smp_halt_other_cpus(void) {
  if (!madt_valid || topology.cpu_count <= 1u) return;
  for (uint32_t i = 1u; i < topology.cpu_count; ++i) {
    if (topology.online_count > 1u || slots[i].apic_id != slots[0].apic_id) {
      (void)apic_send_init(slots[i].apic_id);
    }
  }
  x64_timebase_wait_us(5000u);
}

void smp_ipi_ack(void) {
  uint32_t id = apic_id();
  apic_eoi();
  for (uint32_t i = 1; i < topology.cpu_count; ++i) {
    if (slots[i].apic_id != id) continue;
    unsigned expected = AP_READY;
    (void)__atomic_compare_exchange_n(&ap_start_state[i], &expected,
                                     AP_IPI_RECEIVED, 0, __ATOMIC_RELEASE,
                                     __ATOMIC_RELAXED);
    return;
  }
}

static int start_ap(uint32_t index) {
  uint32_t id = slots[index].apic_id;
  uint8_t vector = (uint8_t)(trampoline >> 12);
  __atomic_store_n(&ap_start_state[index], AP_STARTING, __ATOMIC_RELEASE);
  if (apic_send_init(id) != 0) return -1;
  x64_timebase_wait_us(10000);
  if (apic_send_startup(id, vector) != 0) return -1;
  if (wait_for(index, AP_READY, 200) != 0) {
    if (apic_send_startup(id, vector) != 0 ||
        wait_for(index, AP_READY, AP_BOOT_TIMEOUT_US) != 0)
      return -1;
  }
  return apic_send_fixed(id, SMP_IPI_VECTOR) == 0
             ? wait_for(index, AP_ACKED, AP_BOOT_TIMEOUT_US)
             : -1;
}

static void serial_uint(uint32_t value) {
  char digits[10];
  unsigned count = 0;
  do {
    digits[count++] = (char)('0' + value % 10u);
    value /= 10u;
  } while (value);
  while (count) com1_putc(digits[--count]);
}

static void log_cpu(const char *prefix, const struct cpu_info *cpu) {
  com1_puts(prefix);
  serial_uint(cpu->cpu_index);
  com1_puts(" apic=");
  serial_uint(cpu->apic_id);
  com1_puts("\r\n");
}

static void start_secondaries(int transport_ready) {
  topology.online_count = 1;
  log_cpu("[smp] online cpu=", &topology.cpus[0]);
  for (uint32_t i = 1; i < topology.cpu_count; ++i) {
    struct cpu_info *cpu = &topology.cpus[i];
    cpu->state = CPU_STATE_STARTING;
    if (transport_ready && start_ap(i) == 0) {
      cpu->state = CPU_STATE_ONLINE;
      scheduler_work_set_online(i, 1);
      ++topology.online_count;
      log_cpu("[smp] online cpu=", cpu);
    } else {
      __atomic_store_n(&ap_start_state[i], AP_INACTIVE, __ATOMIC_RELEASE);
      cpu->state = CPU_STATE_HALTED;
      scheduler_work_set_online(i, 0);
      log_cpu("[smp] startup failed cpu=", cpu);
    }
  }
  com1_puts("[smp] ready online=");
  serial_uint(topology.online_count);
  com1_puts(" discovered=");
  serial_uint(topology.cpu_count);
  com1_puts("\r\n");
}

void smp_boot(const struct boot_handoff *handoff) {
  struct acpi_madt_info madt;
  const uint32_t bsp = apic_initial_id();
  topology.bsp_apic_id = bsp;
  topology.cpus[0].apic_id = bsp;

  if (!handoff || (handoff->runtime_flags & BOOT_HANDOFF_RUNTIME_BOOT_SERVICES_ACTIVE) ||
      !x64_platform_tables_active()) {
    com1_puts("[smp] firmware owns application processors\r\n");
    start_secondaries(0);
    return;
  }
  if (acpi_madt_snapshot(&madt) != 0) {
    com1_puts("[smp] MADT unavailable\r\n");
    start_secondaries(0);
    return;
  }

  madt_valid = 1;
  if (madt.truncated) com1_puts("[smp] MADT topology exceeds capacity\r\n");
  lapic_address = madt.lapic_address;
  need_x2apic = bsp >= UINT8_MAX;
  int bsp_described = 0;
  for (unsigned i = 0; i < madt.cpu_count; ++i) {
    const uint32_t id = madt.cpu_ids[i];
    if (id == bsp) {
      bsp_described = 1;
      continue;
    }
    if (topology.cpu_count == SMP_MAX_CPUS) continue;
    struct cpu_info *cpu = &topology.cpus[topology.cpu_count];
    cpu->apic_id = id;
    cpu->cpu_index = topology.cpu_count++;
    need_x2apic |= id >= UINT8_MAX;
  }
  if (!bsp_described && !madt.truncated) {
    com1_puts("[smp] MADT omits the boot processor\r\n");
    start_secondaries(0);
    return;
  }

  uint64_t page;
  if (topology.cpu_count > 1 &&
      apic_prepare_ipi(lapic_address, need_x2apic) == 0 &&
      apic_id() == bsp &&
      acpi_s3_select_wake_page(handoff, vmm_identity_is_writable, &page) == 0) {
    /* The PMM reserves all RAM below 1 MiB. Keep the EFI conventional page
     * assigned to SMP, including across a late SIPI or an S3 resume. */
    for (uint32_t i = 0; i < SMP_MAX_CPUS; ++i) slots[i].apic_id = UINT32_MAX;
    for (uint32_t i = 1; i < topology.cpu_count; ++i) {
      struct ap_context *ap = &contexts[i - 1];
      uint64_t stack_top = (uintptr_t)(ap->stack + sizeof(ap->stack));
      slots[i] = (struct ap_boot_slot){topology.cpus[i].apic_id, i, stack_top};
      topology.cpus[i].kernel_stack = (uint64_t *)(uintptr_t)stack_top;
      x64_copy_kernel_gdt(ap->gdt);
      ap->tss.rsp0 = stack_top;
      ap->tss.ist1 = (uintptr_t)(ap->df_stack + sizeof(ap->df_stack));
      ap->tss.iomap_base = sizeof(ap->tss);
    }
    if (x64_prepare_realmode_page(page, vmm_kernel_pml4_phys(),
                                  (uintptr_t)x64_ap_entry, (uintptr_t)slots) == 0)
      trampoline = page;
  }
  start_secondaries(trampoline != 0);
}

void smp_resume(void) {
  if (trampoline)
    start_secondaries(apic_prepare_ipi(lapic_address, need_x2apic) == 0);
}

uint64_t smp_trampoline_page(void) { return trampoline; }
uint32_t smp_cpu_count(void) { return topology.cpu_count; }
uint32_t smp_online_count(void) { return topology.online_count; }
int smp_available(void) { return madt_valid; }

struct cpu_info *smp_current_cpu(void) {
  const uint32_t id = apic_initial_id();
  for (uint32_t i = 0; i < topology.cpu_count; ++i)
    if (topology.cpus[i].apic_id == id) return &topology.cpus[i];
  return NULL;
}

struct cpu_info *smp_cpu_at(uint32_t index) {
  return index < topology.cpu_count ? &topology.cpus[index] : NULL;
}

void smp_get_info(struct smp_info *out) {
  if (out) *out = topology;
}

static struct spinlock g_tlb_lock = SPINLOCK_INIT;
static uint64_t g_tlb_target_cr3;
static uint64_t g_tlb_start;
static size_t g_tlb_pages;
static uint32_t g_tlb_acks;
static uint64_t g_tlb_ack_total;

static inline uint64_t smp_read_cr3(void) {
  uint64_t v;
  __asm__ volatile("movq %%cr3, %0" : "=r"(v));
  return v;
}

static inline void smp_write_cr3(uint64_t v) {
  __asm__ volatile("movq %0, %%cr3" : : "r"(v) : "memory");
}

void smp_tlb_shootdown_ack(void) {
  uint64_t target = __atomic_load_n(&g_tlb_target_cr3, __ATOMIC_ACQUIRE);
  uint64_t cur = smp_read_cr3();
  if (target == 0ULL || (cur & ~0xFFFULL) == target) {
    size_t pages = __atomic_load_n(&g_tlb_pages, __ATOMIC_ACQUIRE);
    uint64_t start = __atomic_load_n(&g_tlb_start, __ATOMIC_ACQUIRE);
    if (pages > 0u && pages <= 16u) {
      for (size_t i = 0u; i < pages; ++i) {
        uint64_t va = start + (uint64_t)i * (uint64_t)VMM_PAGE_SIZE;
        __asm__ volatile("invlpg (%0)" : : "r"(va) : "memory");
      }
    } else {
      smp_write_cr3(cur);
    }
  }
  apic_eoi();
  (void)__atomic_fetch_add(&g_tlb_ack_total, 1u, __ATOMIC_RELAXED);
  (void)__atomic_fetch_add(&g_tlb_acks, 1u, __ATOMIC_RELEASE);
}

uint64_t smp_tlb_ack_total(void) {
  return __atomic_load_n(&g_tlb_ack_total, __ATOMIC_ACQUIRE);
}

void smp_tlb_shootdown(uint64_t cr3_phys, uint64_t start, size_t pages) {
  uint32_t self_apic;
  uint32_t expected = 0u;
  uint64_t t0;
  if (topology.online_count <= 1u) return;
  /* Keep IF enabled while acquiring g_tlb_lock: smp_tlb_shootdown_ack() is
   * lock-free, so two CPUs calling shootdown simultaneously can still service
   * each other's IPI without deadlocking until timeout. */
  spin_lock(&g_tlb_lock);
  self_apic = apic_id();
  __atomic_store_n(&g_tlb_target_cr3, cr3_phys & ~0xFFFULL, __ATOMIC_RELEASE);
  __atomic_store_n(&g_tlb_start, start, __ATOMIC_RELEASE);
  __atomic_store_n(&g_tlb_pages, pages, __ATOMIC_RELEASE);
  __atomic_store_n(&g_tlb_acks, 0u, __ATOMIC_RELEASE);
  for (uint32_t i = 0u; i < topology.cpu_count; ++i) {
    if (topology.cpus[i].state != CPU_STATE_ONLINE) continue;
    if (topology.cpus[i].apic_id == self_apic) continue;
    if (apic_send_fixed(topology.cpus[i].apic_id, SMP_TLB_VECTOR) == 0) {
      expected++;
    }
  }
  t0 = x64_timebase_now_us();
  while (__atomic_load_n(&g_tlb_acks, __ATOMIC_ACQUIRE) < expected) {
    __asm__ volatile("pause" ::: "memory");
    if (x64_timebase_now_us() - t0 > 50000u) break;
  }
  spin_unlock(&g_tlb_lock);
}
