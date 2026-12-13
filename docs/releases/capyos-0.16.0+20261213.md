# CapyOS 0.16.0+20261213

Data: `2026-12-13`
Canal: `stable`

## Resumo da release

A versão `0.16.0+20261213` conclui a **Etapa 14 (SMP Multicore, Containers por Aplicação e Reserva Anti-Travamento)** e consolida o instalador paralelo da **Etapa 13**, atualizando o repositório irmão para `CapyUI v2.29.0`.

### Principais entregas

- **SMP Multicore x86-64 em produção (`MADT`/`LAPIC`/`IOAPIC`/IPIs):** descoberta completa dos núcleos físicos/virtuais, pilhas/GDT/TSS isolados por CPU, filas por núcleo, preempção com salvamento x87/SSE, roubo de trabalho e execução Ring-3 automática nos APs secundários.
- **Reserva Física Obrigatória (`Tier 0` Core + `Tier 1` Desktop):** alocador físico `PMM` SMP-safe garante reservas intocáveis de RAM para núcleo e compositor/input/shell desktop (`12%` Core e `8%` Desktop dentro dos limites calculados na inicialização de `vmm_init`), blindando a interface contra exaustão por aplicativos de usuário.
- **Containers `capy-container-v1`, Cotas e OOM Seletivo:** cada aplicação roda isolada em container próprio com tetos de RAM física/virtual (`capy_mmap`/`capy_munmap`/`capy_brk`), cota de CPU por janela (`AP` + `BSP`), limite de FDs e janelas, máscara de capacidades, detector de travamento (`heartbeat watchdog`) e OOM seletivo que poupa `Tier 0` e `Tier 1`.
- **Forçar Encerramento Instantâneo (`Ctrl+Alt+Esc` & `CapyUI v2.29.0`):** novo atalho global `KEY_FORCE_QUIT` e aba **Containers** no Gerenciador de Tarefas do `CapyUI v2.29.0`, encerrando processos travados/abusivos com recuperação integral de memória/handles (`0` vazamentos em `1.888 us` no QEMU e `37 us` no VMware).
- **Instalador Paralelo (Etapa 13 consolidada):** provisioning inicial e pacote `capyai-model` baixados por pool HTTPS paralelo (4 workers por padrão) com SHA-256 incremental, staging em streaming, retomada por HTTP Range e fila detalhada de progresso.
- **Validação completa:** `make -j8 test` com ASan/UBSan (`test-container-quotas`, `test-smp-scheduler`, `test-browser-js-dom`, `test-browser-media`), `audit_source_layout.py --strict`, `version-audit`, gates hostis anti-travamento e SMP+HTTP em QEMU/KVM e **VMware Workstation 26.0.1** (cursor máximo `12.79 ms` QEMU / `6.46 ms` VMware sob carga hostil).

## Evidências

- Aceite Etapa 14 (Containers & Anti-Travamento): [etapa14-containers-antifreeze-20261213.md](../operations/etapa14-containers-antifreeze-20261213.md)
- Documentos SMP anteriores: [etapa14-smp-x86-64-20261211.md](../operations/etapa14-smp-x86-64-20261211.md) · [etapa14-escalonamento-multicore-20261212.md](../operations/etapa14-escalonamento-multicore-20261212.md)
- Aceite Etapa 13 (Instalador Paralelo): [etapa13-installer-parallel-20261211.md](../operations/etapa13-installer-parallel-20261211.md)
- Plano mestre: [capyos-master-plan.md](../plans/active/capyos-master-plan.md)
- Matriz de compatibilidade: [compatibility-matrix.md](../reference/integration/compatibility-matrix.md)
