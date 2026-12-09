# Download Throughput & Heavy Disk I/O Responsiveness Slice

Date: 2026-12-07. Scope: `CapyOS` + `CapyUI` + `governance/`. Local engineering slice (uncommitted worktrees preserved; no git commit/tag/version bump).

## Diagnosed Bottlenecks & Root Causes

1. **System/mouse freezes & scheduler contention under heavy disk/module writes:**
   - Contended kernel mutexes/semaphores spun or interfered with scheduler state, while `kmem64.c` performed allocation zeroing under IRQ-disabled lock and `scheduler_tick()` lacked immediate higher-priority preemption under `SCHED_POLICY_PRIORITY`.
   - `capyai_model_delivery.c` and `kernel_services_capypkg.c` ran large module installation/staging loops at normal priority without CPU quota throttling.
   - `scheduler_preempt_disable()` / `scheduler_preempt_enable()` was held across multi-sector storage transfers in `capyai_model_store.c`, `crypt_aes_xts.c`, and `chunk_wrapper.c`, while AHCI, StorVSC, and NVMe drivers busy-spun with interrupts or preemption effectively stalling desktop input polling.
   - During concurrent preemptive testing (`capyai --gui-plan-smoke`), `schedule()` in `src/kernel/scheduler.c` also lacked an IRQ-disable critical section across `task_set_current(next)` / `arch_sched_apply_kernel_stack(next)` / `context_switch`, allowing APIC IRQ0 re-entrancy on voluntary `schedule()` calls when a higher-priority task became `READY`.

2. **Crypto, checksum, and storage copy bottlenecks:**
   - Slow bytewise AES-256-XTS (`crypt_aes_xts.c`), unoptimized SHA-256 block feeding (`sha256.c`), bitwise CRC32/CRC32C loops (`capyfs_v3_super.c`, `journal.c`), and small sector-by-sector PIO/NVMe loops throttled disk writes and increased CPU dwell time.

3. **Slow download & HTTP/TLS fetch paths:**
   - Small TCP receive window without RFC 7323 window scaling, copying OOO paths, per-segment lock contention, unbatched E1000/VirtIO descriptor updates, lack of HTTP/1.1 persistent keep-alive pooling + zero-copy body buffering, and full TLS 1.2 handshakes per chunk without session resumption.

## Implemented Fixes

- **Preemption, locking, and IRQ safety (`CapyOS`):**
  - [`src/kernel/scheduler.c`](../../src/kernel/scheduler.c): added `sched_irq_save_disable()` / `sched_irq_restore()` around `schedule()`, `scheduler_add()`, `scheduler_remove()`, `scheduler_unblock()`, `scheduler_block_current()`, and `scheduler_sleep_current()`, plus immediate higher-priority wakeup preemption inside `SCHED_POLICY_PRIORITY` ticks.
  - [`src/kernel/spinlock.c`](../../src/kernel/spinlock.c) & [`src/kernel/worker.c`](../../src/kernel/worker.c): blocking wait-channel `mutex_lock`/`semaphore_down` keeping `IF=0` across `task_block -> task_yield`, and running `task_unblock_channel` inside IRQ-disabled locks.
  - [`src/arch/x86_64/kmem64.c`](../../src/arch/x86_64/kmem64.c): added `g_kmem_lock` and moved 64-bit `memzero_internal()` outside the IRQ-disabled critical section.
  - [`src/services/capyai/capyai_model_delivery.c`](../../src/services/capyai/capyai_model_delivery.c) & [`src/arch/x86_64/kernel_services_capypkg.c`](../../src/arch/x86_64/kernel_services_capypkg.c): switched heavy background model delivery and capypkg bootstrap workers to `TASK_PRIORITY_LOW` with a `7/10` tick CPU quota.
  - [`include/fs/vfs.h`](../../include/fs/vfs.h), [`src/fs/vfs/vfs_lock.c`](../../src/fs/vfs/vfs_lock.c), [`src/fs/vfs/vfs.c`](../../src/fs/vfs/vfs.c), [`src/arch/x86_64/kernel_services.c`](../../src/arch/x86_64/kernel_services.c), [`src/arch/x86_64/kernel_services_work.c`](../../src/arch/x86_64/kernel_services_work.c): replaced coarse preemption disables with re-entrant `g_vfs_io_mutex` (`vfs_io_lock/unlock` guarded on valid `task_current()`) and `vfs_io_is_contended()` non-blocking service-poll deferrals.
  - [`src/services/capyai/capyai_model_store.c`](../../src/services/capyai/capyai_model_store.c), [`src/security/crypt_aes_xts.c`](../../src/security/crypt_aes_xts.c), [`src/fs/storage/chunk_wrapper.c`](../../src/fs/storage/chunk_wrapper.c), [`src/fs/capyfs/runtime/file_io.c`](../../src/fs/capyfs/runtime/file_io.c), [`src/fs/capyfs/v3/capyfs_v3_extents.c`](../../src/fs/capyfs/v3/capyfs_v3_extents.c): removed `scheduler_preempt_disable`, added mutex serialization + inter-64 KiB extent `task_yield()`, gated chunk skip check cleanly, and removed redundant post-write readback.
  - [`src/drivers/storage/ahci.c`](../../src/drivers/storage/ahci.c), [`src/drivers/storage/storvsc_block.c`](../../src/drivers/storage/storvsc_block.c), [`include/drivers/nvme.h`](../../include/drivers/nvme.h), [`include/drivers/nvme/nvme_commands.h`](../../include/drivers/nvme/nvme_commands.h), [`src/drivers/nvme/nvme_commands.c`](../../src/drivers/nvme/nvme_commands.c), [`src/drivers/nvme/nvme.c`](../../src/drivers/nvme/nvme.c): mutex synchronization, yielding wait polling, 64-bit bulk copies, and 64 KiB PRP-list NVMe multi-block runs.

- **Crypto, CRC, and Network/HTTP/TLS Throughput (`CapyOS`):**
  - [`src/security/internal/aes_tables.h`](../../src/security/internal/aes_tables.h), [`src/security/crypt_aes_xts.c`](../../src/security/crypt_aes_xts.c), [`src/security/crypt.c`](../../src/security/crypt.c), [`src/security/sha256.c`](../../src/security/sha256.c), [`src/fs/capyfs/v3/capyfs_v3_super.c`](../../src/fs/capyfs/v3/capyfs_v3_super.c), [`src/fs/journal/journal.c`](../../src/fs/journal/journal.c): 32-bit T-table AES-256-XTS (`181.0 MB/s` encrypt / `213.9 MB/s` decrypt in 16 MiB host micro-benchmark), direct 64-byte SHA-256 transforms, and 256-entry CRC32C/CRC32 lookup tables.
  - [`include/net/tcp.h`](../../include/net/tcp.h), [`src/net/protocols/tcp.c`](../../src/net/protocols/tcp.c), [`src/net/core/stack.c`](../../src/net/core/stack.c), [`src/net/services/socket.c`](../../src/net/services/socket.c), [`src/drivers/net/e1000.c`](../../src/drivers/net/e1000.c), [`src/drivers/net/virtio_net.c`](../../src/drivers/net/virtio_net.c): 512 KiB TCP ring buffer, RFC 7323 WSCALE=4, lockless TX frame assembly, zero-copy in-ring OOO spans, delayed ACKs + `tcp_flush_acks()`, progressive socket backoff, and batched RX/TX descriptor handling.
  - [`include/net/http.h`](../../include/net/http.h), [`src/net/services/http/`](../../src/net/services/http/http_internal.h), [`src/security/tls.c`](../../src/security/tls.c): 6-slot HTTP/1.1 persistent keep-alive pool, 64 KiB direct zero-copy body streaming, single stale retry on idempotent `GET`/`HEAD`, and 8-slot LRU TLS 1.2 session resumption cache guarded for verified sessions only (all fail-closed crypto/TLS checks preserved).

## Validation Results (Post-Final-Edit)

| Gate | Environment | Observed Result |
|---|---|---|
| `smoke_x64_capyai_model.py` (`PROFILE=full`) | WSL2 QEMU (`q35`, TCG, 1024M, E1000 + HTTP bundle) | **PASS** — `[ok] authenticated Full first-boot delivery in 125.3s`, `[ok] offline inference in 30.1s`, `[capyai-gui-plan-smoke] preload_pumps=3827 total_pumps=54152`, `[capyai-gui-plan-smoke] TaskPlan v1 3-step verified OK`, `[ok] FunctionGemma ranked in CapyOS ring 3 before and after an offline reboot` |
| `make smoke-x64-qemu-capyai-gui-async TOOLCHAIN64=elf` | WSL2 QEMU | **PASS** — `[smoke] capyai-gui-async ready`, exit `0` |
| `make smoke-x64-qemu-acpi-power smoke-x64-qemu-acpi-battery TOOLCHAIN64=elf` | WSL2 QEMU + OVMF | **PASS** — exit `0` |
| Clean production build (`clean`, `-j8 all64`, `iso-uefi`, `manifest64`, `TOOLCHAIN64=elf`) | WSL2 (`x86_64-elf-gcc`) | **PASS** — exit `0` |
| `make -C CapyOS -j8 test TOOLCHAIN64=elf` | WSL2 host tests | **PASS** — `test_mutex_and_priority` (`[PASS] test_mutex_and_priority`), `test_capyfs_v3_extents_merkle`, `test_capyfs_v3_bounded_fsck`, and full test target exited `0` |
| `make -C CapyOS test-acpi-power ACPI_TEST_FLAGS=-fsanitize=address,undefined TOOLCHAIN64=elf` | WSL2 (`gcc`, ASan+UBSan) | **PASS** — `[acpi-tables] 269 checks, 0 failures`, `[acpi-aml] 14 checks, 0 failures`, `[acpi-ec-bat] 41 checks, 0 failures`, `[taskbar-bat] 16 checks, 0 failures`, `Ran 3 tests OK`, `[uefi-acpi] 15 checks, 0 failures` |
| `make -C CapyUI validate lint-desktop-session CAPYOS_INCLUDE=../CapyOS/include` | WSL2 (`cc -std=c11 -Werror -pedantic`) | **PASS** — `348` widget contracts, decoupling, media/logout contracts, desktop-session syntax check exited `0` |

- **Pending physical hardware check:** Physical laptop/battery hardware testing remains bypassed/deferred by operator decision as documented in [`etapa11b-acpi-aml-battery-20261207.md`](etapa11b-acpi-aml-battery-20261207.md).

## 2026-12-08 Follow-Up: Synchronous Pre-Boot AI Provisioning & Remaining Disk-Write Freeze Elimination

### Diagnosed Remaining Root Causes

1. **Post-boot background AI model delivery:**
   - `modules.c` previously gated synchronous FunctionGemma staging on `INSTALL_PROFILE_FULL` only (leaving `CUSTOM` + `org.capyos.ai.assistant` incomplete at first boot), offered a `[b]` continue-in-background fallback, and invoked `capyai_fg_delivery_poll()` from `kernel_services.c` after desktop/login boot.
   - `capyai_model_delivery.c` called `http_download_https()` with no sub-part byte progress callback, causing the first-boot bar to sit static for seconds per 4 MiB part.
2. **Heavy disk-write stalls & B+Tree / WAL / driver polling:**
   - `v3_inode_write_bytes()` (`capyfs_v3_extents.c`) probed up to 15 subsequent logical blocks individually via `v3_lookup_extent()` on every 64 KiB append, causing redundant B+Tree Merkle HMAC + CRC32C passes.
   - `v3_commit_super()` (`capyfs_v3_super.c`) issued duplicate hardware `FLUSH` barriers in Phase A (when WAL active) and Phase E (`journal_checkpoint` flush immediately after Phase D's flush), while `journal_commit()` (`journal.c`) and `buffer_cache_sync()` / `buffer_cache_sync_unpinned()` (`buffer_cache.c`) issued single-block writes without contiguous run coalescing or yields.
   - `vfs_write()` (`vfs.c`) held `g_vfs_io_mutex` across arbitrary multi-megabyte transfers.
   - `ata_pio.c` disabled scheduler preemption (`scheduler_preempt_disable()`), spun up to `2,000,000` loops without yielding, and wrote single 512 B sectors; `ahci_port_wait_idle()`, `ahci_exec_nodata_classified()`, `nvme_poll_pause()`, and `storvsc_block.c` either spun without yielding or had coarse yield cadences.
   - `platform_timer.c` failed `x64_platform_timer_start_scheduler()` if PIT and APIC coexisted; `kernel_networkd_maybe_dhcp()` stalled the desktop thread up to `2500 ms`; `g_desktop_task` ran at `TASK_PRIORITY_NORMAL` without a block-layer cursor yield hook.

### Implemented Fixes (`CapyOS` + `CapyUI`)

- **Synchronous Pre-Boot & Pre-Login AI Readiness:**
  - [`include/net/http.h`](../../include/net/http.h), [`src/net/services/http/redirect_download.c`](../../src/net/services/http/redirect_download.c): added `http_download_https_progress()`.
  - [`include/services/capyai_model_store.h`](../../include/services/capyai_model_store.h), [`src/services/capyai/capyai_model_store.c`](../../src/services/capyai/capyai_model_store.c), [`src/services/capyai/capyai_model_delivery.c`](../../src/services/capyai/capyai_model_delivery.c), [`src/arch/x86_64/kernel_services.c`](../../src/arch/x86_64/kernel_services.c): retired background `"capyai-delivery"` worker polling, added `capyai_fg_store_stage_observed()` + `capyai_fg_install_model_observed()` sub-phase/byte progress and `capyai_fg_delivery_needs_prelogin_stage()`.
  - [`src/config/internal/modules_progress.h`](../../src/config/internal/modules_progress.h), [`src/config/first_boot/modules_progress.c`](../../src/config/first_boot/modules_progress.c), [`src/config/first_boot/modules.c`](../../src/config/first_boot/modules.c), [`src/config/internal/first_boot_internal.h`](../../src/config/internal/first_boot_internal.h), [`src/config/system_setup.c`](../../src/config/system_setup.c): enabled synchronous FunctionGemma provisioning for both `FULL` and `CUSTOM` + `org.capyos.ai.assistant`, removed all `[b]` background-deferral paths, added live sub-part download/verify/write progress rendering, and added pre-login `first_boot_ensure_ai_model_ready()` gate in `system_login()`.
- **CapyFS v3, WAL, Buffer Cache, VFS & Storage Drivers:**
  - [`include/fs/block.h`](../../include/fs/block.h), [`src/fs/storage/block_device.c`](../../src/fs/storage/block_device.c): added `block_device_set_yield_hook()` / `block_device_yield()`.
  - [`src/fs/capyfs/v3/capyfs_v3_btree.c`](../../src/fs/capyfs/v3/capyfs_v3_btree.c), [`src/fs/capyfs/v3/capyfs_v3_extents.c`](../../src/fs/capyfs/v3/capyfs_v3_extents.c), [`src/fs/capyfs/v3/internal/capyfs_v3_internal.h`](../../src/fs/capyfs/v3/internal/capyfs_v3_internal.h): added `v3_lookup_extent_or_next()` eliminating the 15-lookup append loop, plus `block_device_yield()` across reads and CoW writes.
  - [`include/fs/journal.h`](../../include/fs/journal.h), [`src/fs/journal/journal.c`](../../src/fs/journal/journal.c), [`src/fs/capyfs/v3/capyfs_v3_super.c`](../../src/fs/capyfs/v3/capyfs_v3_super.c), [`src/fs/cache/buffer_cache.c`](../../src/fs/cache/buffer_cache.c), [`src/fs/vfs/vfs.c`](../../src/fs/vfs/vfs.c): word-aligned WAL zero/copy, contiguous `journal_write_blocks()`, `journal_checkpoint_flushed()` skipping the redundant Phase A/E flushes (`<= 5` flushes/epoch verified), sorted 64 KiB coalesced `buffer_cache_sync_filtered()`, and 64 KiB `vfs_write()` lock slicing with inter-slice yields.
  - [`src/drivers/storage/ata_pio.c`](../../src/drivers/storage/ata_pio.c), [`src/drivers/storage/ahci.c`](../../src/drivers/storage/ahci.c), [`src/drivers/nvme/nvme.c`](../../src/drivers/nvme/nvme.c), [`src/drivers/storage/storvsc_block.c`](../../src/drivers/storage/storvsc_block.c): mutex-protected yielding ATA PIO with 32-sector `read_run_ex`/`write_run_ex`, plus yielding AHCI/NVMe/StorVSC waits via `block_device_yield()`.
- **Desktop Preemption & Cursor Responsiveness (`CapyOS` + `CapyUI`):**
  - [`src/arch/x86_64/platform_timer.c`](../../src/arch/x86_64/platform_timer.c), [`src/arch/x86_64/kernel_services.c`](../../src/arch/x86_64/kernel_services.c), [`src/arch/x86_64/kernel_services_work.c`](../../src/arch/x86_64/kernel_services_work.c), [`CapyUI/src/desktop/desktop_runtime.c`](../../../CapyUI/src/desktop/desktop_runtime.c): LAPIC fallback when PIT+APIC coexist, non-blocking `networkd-dhcp` worker + VFS-contention guards on `update_agent`, `TASK_PRIORITY_HIGH` desktop priority, timer activation regardless of audio state, and live `desktop_io_yield` / `desktop_net_yield` cursor pumping.

### Follow-Up Verification Results (2026-12-08)

| Gate | Environment | Observed Result |
|---|---|---|
| `audit_source_layout.py --repo CapyOS --strict` | WSL2 | **PASS** — `Warnings: none` |
| `make -C CapyOS -j8 test test-capyfs-v3 test-capyfs-scale-and-crash test-capyai-full-profile-and-perms TOOLCHAIN64=elf` | WSL2 host tests | **PASS** — `[ok] coalesced WAL/cache sync (flushes/epoch=5 <= 5, yield_calls=33) verified`, `[ok] synchronous pre-login / zero-background AI delivery gate verified`, exit `0` |
| `make -C CapyOS test-acpi-power CFLAGS_EXTRA='-fsanitize=address,undefined -fno-omit-frame-pointer' TOOLCHAIN64=elf` | WSL2 (`gcc`, ASan+UBSan) | **PASS** — `[acpi-tables] 269 checks`, `[acpi-aml] 14 checks`, `[acpi-ec-bat] 41 checks`, `[taskbar-bat] 16 checks`, `[uefi-acpi] 15 checks`, `Ran 3 tests OK` |
| `make -C CapyUI validate lint-desktop-session CAPYOS_INCLUDE=../CapyOS/include` | WSL2 | **PASS** — `348` widget contracts + desktop-session syntax OK |
| `python3 tools/scripts/smoke_x64_capyai_model.py --artifact-dir build --bundle /tmp/fg-transport --automatic` | WSL2 QEMU (`q35`, TCG, 1024M) | **PASS** — `[ok] authenticated Full first-boot delivery in 153.2s`, `[ok] offline inference in 31.8s`, `[ok] FunctionGemma ranked in CapyOS ring 3 before and after an offline reboot` |
| `make smoke-x64-qemu-capyai-gui-async smoke-x64-qemu-acpi-power smoke-x64-qemu-acpi-battery TOOLCHAIN64=elf` | WSL2 QEMU + OVMF | **PASS** — all 3 exited `0` |
