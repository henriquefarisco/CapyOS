#ifndef ARCH_X86_64_SMP_H
#define ARCH_X86_64_SMP_H

#define SMP_IPI_VECTOR 0xF1
#define SMP_TLB_VECTOR 0xF2
#define SMP_WORK_TIMER_VECTOR 0xE0
#define SMP_MAX_CPUS 16

#ifndef __ASSEMBLER__
#include <stddef.h>
#include <stdint.h>

enum cpu_state {
  CPU_STATE_OFFLINE = 0,
  CPU_STATE_STARTING,
  CPU_STATE_ONLINE,
  CPU_STATE_IDLE,
  CPU_STATE_HALTED
};

struct cpu_info {
  uint32_t apic_id;
  uint32_t cpu_index;
  enum cpu_state state;
  int is_bsp;
  uint64_t *kernel_stack;
  uint64_t ticks;
  uint32_t current_task_pid;
};

struct smp_info {
  uint32_t cpu_count;
  uint32_t bsp_apic_id;
  uint32_t online_count;
  struct cpu_info cpus[SMP_MAX_CPUS];
};

struct boot_handoff;
void smp_boot(const struct boot_handoff *handoff);
void smp_resume(void);
uint64_t smp_trampoline_page(void);
void smp_ipi_ack(void);
void smp_tlb_shootdown_ack(void);
void smp_tlb_shootdown(uint64_t cr3_phys, uint64_t start, size_t pages);
uint64_t smp_tlb_ack_total(void);
int smp_wake_cpu(unsigned cpu);
void smp_halt_other_cpus(void);
uint32_t smp_cpu_count(void);
uint32_t smp_online_count(void);
struct cpu_info *smp_current_cpu(void);
struct cpu_info *smp_cpu_at(uint32_t index);
void smp_get_info(struct smp_info *out);
int smp_available(void);
#endif /* !__ASSEMBLER__ */

#endif /* ARCH_X86_64_SMP_H */
