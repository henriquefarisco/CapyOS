# Evidência Operacional — Etapa 16: Ecossistema Nativo Autônomo, SDK Nativo v1 e Maximização de Hardware (2026-12-15)

## 1. Resumo da Entrega

- **CapyLang `0.2.0`** (`feat/etapa16-capylang-host-v1-benchmarks`): ABI `capy-lang-host v1`, emissão `--abi-version 1`, 5 scripts benchmark determinísticos (`snake.cl`, `asteroids.cl`, `ui_glass_demo.cl`, `sandbox_escape.cl`, `infinite_loop.cl`) e suíte `benchmarks_host_v1.rs`.
- **CapyBenchmark `0.0.13`** (`feat/etapa16-native-benchmark-integration`): coletor nativo `capy_benchmark_collector` e contrato `capy-benchmark-report v1`.
- **CapyOS (`feat/etapa16-native-ecosystem-sdk-perf`)**:
  - **Core Hardware Performance (Wave 16B):** NVMe multi-queue por CPU SMP, AHCI NCQ, cache LRU verificado de extents + read-ahead adaptativo no `CapyFS v3` (`BUFFER_CACHE_MAX=256`), TCP WSCALE dinâmico + `snd_wnd` pacing, TX/RX zero-copy (`E1000`, `VirtIO-Net`, `RTL8821CE`, `NetVSC`), cache de sessão BearSSL userland (8 slots LRU, TTL 300s, wipe volátil) e áudio baixa latência com seqlock lock-free e telemetria persistente.
  - **Syscalls Nativos & ABI Ring-3 (`SYSCALL_COUNT = 55`):** `FD_TYPE_VFS` read/write/create/trunc/append + `SYS_STAT`, `SYS_FSTAT`, `SYS_LSEEK`, `SYS_CLOCK_MONOTONIC_US (51)`, `SYS_AUDIO_TONE (52)`, `SYS_AUDIO_STATUS (53)`, `SYS_CONTAINER_SELF (54)` e wrappers em `capylibc`.
  - **SDK Nativo v1 (`sdk-capyos-v1`):** cabeçalhos freestanding em `sdk/include/capyos/*.h`, `build/sdk/lib/{crt0.o,libcapyos.a}`, helpers de display/benchmark em `sdk/src/`, CLI `sdk/bin/capyos-sdk` (`build`, `package`, `inspect`, `profile`) com bloqueio fail-closed de headers Linux/POSIX, pacote `org.capyos.sdk.native-1.0.0` e app de amostra `sdk/samples/native-hello-app`.
  - **Runtime `CapyLang` C11 Freestanding (`capy-lang-host v1`):** BLAKE3-128, loader de bytecode v0/ABI v1, VM determinística com orçamento de instruções (`fuel`) e 19 imports sandboxed compilados no binário Ring-3 `capylang.elf` (executado em container `Tier 2`).

## 2. Resultados dos Gates de Validação

### Host & Cross-Repo

| Gate | Comando | Resultado |
| --- | --- | --- |
| `CapyLang` | `make -C CapyLang validate rust-validate package` | PASS (0 falhas; `snake=810709806` / 812 draws; `asteroids=1756891456` / 1151 draws; `ui_glass_demo=1012`) |
| `CapyBenchmark` | `make -C CapyBenchmark validate package` | PASS (`0.0.13`) |
| SDK Nativo v1 | `make -C CapyOS sdk-check test-sdk-native-v1` | PASS (`native-hello-app.elf` 15.592 bytes, `elf_validate()` OK, `<unistd.h>` rejeitado fail-closed) |
| CapyLang Host VM C11 | `make -C CapyOS test-capylang-host-v1 capylang-elf` | PASS (`snake=810709806(812)`, `asteroids=1756891456(1151)`, `ui=1012`, `sandbox=V0016/H0001`, `fuel=V0007/50000`) |
| Core + Wave 16B + Auditorias | `make -C CapyOS test audio-selftest layout-audit version-audit` | PASS (todos os testes unitários, `test-wave16b-perf`, `test_syscall_native`, `test_capylibc_abi`, layout <= 900 LOC) |
| Builds `PROFILE=full` & `core-only` | `make -C CapyOS PROFILE={full,core-only} all64 verify-update-payload-budget` | PASS (`capyos64.bin` = `7.999.456 / 8.388.608` bytes) |

### Smokes Ao Vivo (QEMU/KVM e VMware Workstation, 4 vCPUs / 1024 MiB RAM)

| Gate | Provedor | Telemetria Observada |
| --- | --- | --- |
| `smoke-x64-qemu-capylang` | QEMU/KVM | `ui=1012`, `sandbox=V0016`, `fuel=V0007`, `snake=810709806(812)`, `asteroids=1756891456(1151)`, `elapsed=10751 us`, `container_id=1`, `tier=2`, `rss_pages=16` |
| `smoke-x64-vmware-capylang-container` | VMware Workstation | `ui=1012`, `sandbox=V0016`, `fuel=V0007`, `container_id=1`, `tier=2`, `[smoke] capylang-container ok` |
| `smoke-x64-vmware-capylang-bench-games` | VMware Workstation | `snake=810709806(812)`, `asteroids=1756891456(1151)`, `elapsed=10564 us`, `avg=5282 us`, `container_id=1`, `tier=2`, `rss_pages=16` |
| `smoke-x64-qemu-antifreeze-container` | QEMU/KVM | 4 CPUs, OOM/Core/Desktop intactos, `force-kill=762 us` (0 leaks), `cursor=6300 us` (1130 frames), `paint=3176 us`, `ap_slices=1195` |
| `smoke-x64-vmware-antifreeze-container` | VMware Workstation | 4 CPUs, OOM/Core/Desktop intactos, `force-kill=56 us` (0 leaks), `cursor=5868 us` (1224 frames), `paint=2622 us`, `ap_slices=1229` |
| `smoke-x64-vmware-compositor-60fps` | VMware Workstation | `backend=gop-fb`, `paint_max_us=3840`, `p95_us=1438`, `cursor_max_us=3869`, `dropped=0`, `blur_hits=21`, `smp_tiles=240`, `degradation=0` |

## 3. Artefatos de Release (`build/release-artifacts.sha256`)

- `build/capyos64.bin`: `536d4d7d477b66f270eed00df081881871fc4ba41a3053ac0219fcc66ba8fb7b` (`7.999.456` bytes)
- `build/boot/uefi_loader.efi`: `e46028299499d728e14afe1f1785c7bdaa2c4fb804ed042e0c24fa190bfaad83`
- `build/manifest.bin`: `e50cd994d87e5f1f887117e1f36378578be79171b93e484bbd0035781faa64f5`
- `build/boot_config.bin`: `2ae55e82fe19b88e4eaf4baa10fbf225143b8b7f1e2ca251e152aafcad0f7ea7`
- `build/CapyOS-Installer-UEFI.iso`: `a66f884c29013f908c9d5c2923e69537d7574485b5c4dcc9d6038363eea3ba44`
