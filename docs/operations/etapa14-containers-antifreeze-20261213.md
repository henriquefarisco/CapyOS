# Etapa 14 — SMP Multicore, Containers por Aplicação (`capy-container-v1`) e Reserva Anti-Travamento

Data de aceite: `2026-12-13`  
Release associada: `0.16.0+20261213` (`CapyOS`) + `v2.29.0` (`CapyUI`)

---

## 1. Resumo arquitetural entregue

1. **Reserva Física Obrigatória de Memória para Core e Desktop (`PMM` SMP):**
   - `include/memory/pmm.h`, `src/memory/pmm.c`: enums `pmm_alloc_tier` e estrutura `pmm_tier_reserve_stats`, spinlock atômico IRQ-safe (`pmm_lock`/`pmm_unlock`), alocação controlada por tier (`pmm_alloc_page_for_tier`), cálculo automático em `vmm_init()` (`pmm_configure_default_tier_reserves`) com 12% para `Tier 0` Core (limitado a `[8 MiB, 64 MiB]` e `<= free/5`) e 8% para `Tier 1` Desktop (limitado a `[8 MiB, 32 MiB]` e `<= free/6`), verificação de folga (`pmm_tier_has_headroom`) e exportação de telemetria (`pmm_tier_reserve_stats_get`).
2. **Isolamento por Aplicação (`capy-container-v1`), Cotas e OOM Seletivo:**
   - `include/kernel/container.h`, `src/kernel/container.c`, `src/kernel/container_oom.c`: tabela de até `128` containers (`CONTAINER_MAX = 128u`) distribuídos em 4 tiers QoS (`CAPY_TIER_CORE_CRITICAL = 0`, `CAPY_TIER_DESKTOP_INTERACTIVE = 1`, `CAPY_TIER_APP_CONTAINER = 2`, `CAPY_TIER_BACKGROUND_WORKER = 3`).
   - Cotas rígidas por container: `max_ram_pages`, `cpu_quota_ticks`/`cpu_window_ticks`, `max_fds`, `max_windows` e máscara de capacidades (`CONTAINER_CAP_*`).
   - Detecção de congelamento (`container_note_tick` / `container_watchdog_tick` + `container_record_heartbeat` em `sys_window_poll_event` e `sys_window_present`), seleção de vítima OOM (`container_select_oom_victim`, nunca selecionando `Tier 0` ou `Tier 1`, priorizando `Tier 3` antes de `Tier 2`) e encerramento atômico (`container_force_kill` / `container_force_kill_unresponsive_or_focused`) cancelando trabalho pendente nos APs (`scheduler_work_cancel_user`), encerrando processos filhos órfãos e notificando o compositor para teardown de janelas.
3. **VMM por Demanda e Primitivas Userland (`capylibc`):**
   - `src/memory/vmm_regions.c`, `src/memory/vmm_fault.c`, `src/kernel/syscall.c`, `src/kernel/syscall_gfx.c`: suporte a `sys_mmap`, `sys_munmap`, `sys_brk` sob demanda e `sys_kill` com escopo de container; imposição de cotas RAM/PMM por tier tanto em faltas de página anônimas quanto em `vmm_handle_cow_fault`; exposição em userland via `capy_mmap`, `capy_munmap`, `capy_brk` e `capy_kill` (`userland/lib/capylibc/syscall_stubs.S`).
4. **Escalonamento Multicore & Redução de Contenção no BSP:**
   - Filas de AP ordenadas por `priority_tier` (`scheduler_work_submit_tier`), contabilização e throttling de cota CPU por container em AP e BSP (`scheduler.c`, `scheduler_work.c`), promoção do shell desktop para `Tier 1` (`kernel_runtime_ops.c`), worker de decodificação de áudio (`audio_runtime.c`) em `Tier 1` e broker `capyai-model` limitado ao `Tier 3` (`BACKGROUND_WORKER`, cota `6/10`) em `src/services/capyai/capyai_model_broker.c`.
   - Processos Ring-3 recebem elegibilidade automática nos APs (`ap_eligible = 1`, `ap_user_boundary = 1`) quando `smp_online_count() > 1u`.
5. **Monitor de Containers & Forçar Encerramento no `CapyUI v2.29.0`:**
   - Atalho global `Ctrl+Alt+Esc` (`KEY_FORCE_QUIT = 0x9E`) capturado no polling PS/2 e Hyper-V (`src/arch/x86_64/input_runtime/polling.c`) e atendido em `desktop_runtime.c`.
   - Nova aba **Containers** (`TASK_MANAGER_VIEW_CONTAINERS = 3`) em `task_manager_containers.c` exibindo banner de reserva física Core/Desktop, tier, estado (`[HUNG]`), consumo de RAM, ticks AP/BSP e botão **Force** para encerramento imediato.

---

## 2. Resultados observados em validação (2026-12-13)

### 2.1 Suíte Host (ASan/UBSan + Contratos + Layout + Governança)
- `make -C CapyOS -j8 test`: concluído com código `0` (incluindo `[PASS] test_container_quotas`, `[PASS] test_smp_scheduler`, `[test_browser_js_dom] 19/19`, `[test_browser_media] 8/8`).
- `make -C CapyUI validate && make -C CapyUI package`: `348` contratos validados e pacotes gerados em `build/capypkg/` sem falhas.
- `python3 tools/scripts/audit_source_layout.py --strict`: `1764` arquivos verificados, `Warnings: none`.

### 2.2 Teste Hostil Anti-Travamento (4 vCPUs, 1 GiB RAM)
Workload `capy_stress` executando CPU-burn + RAM-bomb acima da cota + flood de eventos de UI enquanto desktop `Tier 1` mantém desenho de cursor/compositor, OOM seletivo e Force-Quit (`antifreeze-smoke-artifact` + `tools/scripts/smoke_x64_antifreeze.py`):

| Ambiente | CPUs Online | Proteção Core/Desktop/OOM | Estado `[HUNG]` | Latência Force-Kill | Cursor Máximo | Pintura Máxima | Fatias AP | Vazamentos |
|---|---:|---|---|---|---|---:|---:|---:|
| QEMU/KVM | 4 | Protegidos | Detectado | `1888 us` | `12790 us` (`1224` frames) | `2732 us` | `1215` | `0` |
| VMware Workstation 26.0.1 | 4 | Protegidos | Detectado | `37 us` | `6461 us` (`1235` frames) | `1999 us` | `1264` | `0` |

### 2.3 Carga Multicore + HTTP + 10 Apps + Áudio (4 vCPUs, 1 GiB RAM)
Gates `tools/scripts/smoke_smp_http.py qemu` e `make smoke-x64-vmware-smp-stress`:

| Ambiente | Trabalhos Concluídos | Migrações | Cursor Máximo | Pintura Máxima | Fatias Ring-3 nos APs 1–3 |
|---|---:|---:|---:|---:|---|
| QEMU/KVM | `51` | `27` | `10956 us` (`6487` frames) | `8376 us` | `{1: 711, 2: 101, 3: 59}` |
| VMware Workstation 26.0.1 | `51` | `33` | `5509 us` (`7093` frames) | `5948 us` | `{1: 733, 2: 72, 3: 83}` |

*(Nota: todas as VMs VMware foram encerradas após os testes; `vmrun -T ws list` = `Total running VMs: 0`.)*

---

## 3. Documentos anteriores relacionados

- [Inicialização SMP x86-64](etapa14-smp-x86-64-20261211.md)
- [Escalonamento multicore e responsividade](etapa14-escalonamento-multicore-20261212.md)
- [Aceite da Etapa 13 — Instalador paralelo](etapa13-installer-parallel-20261211.md)
