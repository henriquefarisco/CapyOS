#ifndef KERNEL_IRQ_SPINLOCK_H
#define KERNEL_IRQ_SPINLOCK_H

#include <stdint.h>

/* Freestanding header-only IRQ-safe spinlock for SMP kernel synchronization.
 * Matches futex.c semantics; degrades cleanly to atomic ops under UNIT_TEST.
 *
 * Canonical lock hierarchy (outer -> inner; never invert, never sleep/yield
 * or call context_switch while holding any lock):
 *   proc_lock -> task_lock -> sched_lock
 */
struct irq_spinlock {
  volatile unsigned char locked;
};

#define IRQ_SPINLOCK_INIT { 0u }

static inline void irq_spin_init(struct irq_spinlock *l) {
  __atomic_store_n(&l->locked, 0u, __ATOMIC_RELAXED);
}

static inline uint64_t irq_spin_lock(struct irq_spinlock *l) {
  uint64_t flags = 0u;
#if defined(__x86_64__) && !defined(UNIT_TEST)
  __asm__ volatile("pushfq; popq %0; cli" : "=r"(flags) :: "memory");
#endif
  while (__atomic_test_and_set(&l->locked, __ATOMIC_ACQUIRE)) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
    __asm__ volatile("pause" ::: "memory");
#endif
  }
  return flags;
}

static inline void irq_spin_release_keep_irq(struct irq_spinlock *l) {
  __atomic_clear(&l->locked, __ATOMIC_RELEASE);
}

static inline void irq_spin_restore_flags(uint64_t flags) {
#if defined(__x86_64__) && !defined(UNIT_TEST)
  if (flags & 0x200u) __asm__ volatile("sti" ::: "memory");
#else
  (void)flags;
#endif
}

static inline void irq_spin_unlock(struct irq_spinlock *l, uint64_t flags) {
  irq_spin_release_keep_irq(l);
  irq_spin_restore_flags(flags);
}

#endif /* KERNEL_IRQ_SPINLOCK_H */
