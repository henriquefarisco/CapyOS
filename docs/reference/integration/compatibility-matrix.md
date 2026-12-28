# Cross-repo compatibility matrix

**Release 0.16.2+20261228 (2026-12-28 — Papel de parede, regressão de encerramento e consolidação Wave 1–16b):** atualiza os pins coordenados para `CapyUI v0.29.1-alpha` (mantendo a tag histórica `v2.29.0` imutável e compatibilidade retroativa das ABIs `capy-ui-widget v2.22` e `capy-ui-desktop-session v1`), `CapyBrowser v0.8.3` (`0.8.3-alpha`) e `CapyCodecs v0.2.3` (`0.2.3-alpha`), preservando `CapyAI v0.3.1`, `CapyAgent v0.1.0`, `CapyLang v0.2.0`, `CapyBenchmark v0.0.13` e `capyos-base-v3-r2`. Inclui troca dinâmica de papel de parede (presets e imagem PNG/JPEG/BMP do VFS), largura `248 px` no menu de contexto **Águas do Brasil**, colheita imediata de processos órfãos ao fechar aplicativos ring-3, streaming PCM `CAPY_CAP_AUDIO_STREAM_PCM` (bit `13`), `SYS_SHM_CTL`/`SYS_IPC_CTL`, DNS `AAAA`, protótipos built-in ECMA-262, DevTools (`Console`/`Errors`/`Network`), VP9 Perfis 0–3, WebP animado e AV1 Fase 1–2 (`0 B` no kernel).

**Release 0.16.1+20261221 (2026-12-21 — Renumeração alpha e estabilização):** atualiza os pins coordenados para `CapyUI v0.29.0-alpha` (mantendo a tag histórica `v2.29.0` imutável e compatibilidade retroativa das ABIs `capy-ui-widget v2.22` e `capy-ui-desktop-session v1`), `CapyBrowser v0.8.2` (`0.8.2-alpha`) e `CapyCodecs v0.2.2` (`0.2.2-alpha`), preservando `CapyAI v0.3.1`, `CapyAgent v0.1.0`, `CapyLang v0.2.0`, `CapyBenchmark v0.0.13` e `capyos-base-v3-r2`.

**Checkpoint de estabilização pré-commit (2026-12-21 — 7 correções validadas):** mantém as ABIs (`capyos-base v3`, `capy-ui-widget v2.22`, `capy-ui-desktop-session v1`, `capy-browser-core v1`, `capy-js-dom-bridge v1`, `capy-codec-*`, `capy-ai-core v0`). Correções aplicadas e verificadas em host (`CapyUI validate` + `lint-desktop-session`, `CapyOS test` + `layout-audit --strict` + `version-audit` + `all64` + `iso-uefi`), QEMU 2 GiB/4 vCPUs/UEFI/E1000/HDA e boot descartável VMware 2 GiB/4 vCPUs/UEFI/E1000 (`boot_ok=True`, `7.59s`, `fault lines=0`; `shutdown-off` S5 ao vivo validado no QEMU com `rc=0`, VMware S5 interativo pendente de input na UI): (1) fallback automático do `CapyAI` para o planner nativo `capy-ai-core` quando `capyai_fg_infer()` falha; (2) serialização `g_poll_busy`/`g_dhcp_busy`, fallback `siaddr`, `net-mode dhcp` `6000 ms`, drenagem periódica RX (`E1000`) e GC de conexões `FIN_WAIT_1/2`/`CLOSING`/`LAST_ACK`/`TIME_WAIT` em `tcp_timer_tick()`; (3) `acpi_shutdown()`/`acpi_reboot()` com `cli`, `smp_halt_other_cpus()`, parsing `_S5_` (`SLP_TYPa`+`SLP_TYPb`), espera S5 e skip de portas `0x604`/`0xB004` em VMware; (4) menu de contexto **Águas do Brasil** (`204 px`, `r=12`, ícones vetoriais, `Noto Sans`); (5) buffer IRQ dedicado de áudio, fast-path `g_active_astreams`, redução de snapshots em IRQ e `quantum_ticks=4` para `audio-pump` (`hda.wav` `352341` frames / `48 kHz` / `peak=13301` com múltiplos apps); (6) preservação de pixels em `compositor_resize_window()` e reflow sem re-parse/re-fetch em `CAPY_GFX_EV_RESIZE`; (7) Dock com `DOCK_GAP=12`, `DOCK_DIVIDER_GAP=16`, `radius=140` e hover contínuo via `dock_hover_slot_at()`. Artefatos locais: `capyos64.bin` (`00f2fb01...`), `CAPYBRW.ELF` (`d25928b8...`, `LOAD RW` fim `0x014eed10 < 0x04000000`), `CapyOS-Installer-UEFI.iso` (`c404ffac...`, `37251` setores).

**Etapa 16B (2026-12-21 — Navegador Web Autônomo 1.0 & Remoção de Tetos Monolíticos):** preserva os pins coordenados (`CapyOS 0.16.0+20261213`, `CapyUI v2.29.0`, `CapyBrowser v0.8.0`, `CapyCodecs v0.2.0`, `CapyAI v0.3.1`, `CapyAgent v0.1.0`, `CapyLang v0.2.0`, `CapyBenchmark v0.0.13`) e formaliza a transição do modelo embutido de `8 MiB` para entrega de userland em disco no `CapyFS v3` cifrado (`/system/bin/capybrowser.elf`, `/system/share/fonts/noto_sans.bin`), carga ELF em streaming, expansão de `VMM_LOW_KERNEL_CLONE_BASE` (`0x04000000` → `0x10000000`) com `capy_mmap`, lifting dos limites monolíticos de `8/16 MiB` em `capypkg`/OTA/`release_gate.py`, separação estrita OS vs. padrões web genéricos (zero código site-specific, zero bypass de CAPTCHA, `/home/henrique/src/firefox-ref` somente como oráculo externo) e contrato aditivo `capy-browser-core` v2+ rumo ao `CapyOS 1.0`. Ver [`browser-core-integration-contract.md`](browser-core-integration-contract.md).

**Etapa 16 (2026-12-15 — Ecossistema Nativo Autônomo, SDK v1 e Performance de Hardware):** atualiza os pins de ecossistema para `CapyLang v0.2.0` (`capy-lang-host v1`, 5 scripts benchmark determinísticos `.cl` e `--abi-version 1`) e `CapyBenchmark v0.0.13` (`capy-benchmark-report v1` com coletor nativo `capy_benchmark_collector`), mantendo `capyos-base-v3` retrocompatível. No `CapyOS`, entrega: (1) syscalls nativos Ring-3 (`SYSCALL_COUNT = 55`, VFS R/W/create/stat/fstat/lseek, `SYS_CLOCK_MONOTONIC_US`, `SYS_AUDIO_TONE`, `SYS_AUDIO_STATUS`, `SYS_CONTAINER_SELF`); (2) **SDK Nativo v1** (`sdk-capyos-v1`, `libcapyos.a`, `crt0.o`, headers freestanding `sdk/include/capyos/*.h`, CLI `capyos-sdk` com rejeição fail-closed de headers Linux/POSIX e pacote `org.capyos.sdk.native-1.0.0`); (3) **VM `CapyLang` C11 freestanding** (`capy-lang-host v1`, BLAKE3-128, 19 imports sandboxed e binário Ring-3 `capylang.elf` em container `Tier 2`); e (4) **maximização de hardware no core** (NVMe multi-queue por CPU SMP, AHCI NCQ, cache de extents/read-ahead adaptativo no `CapyFS v3`, TCP WSCALE dinâmico + zero-copy RX/TX em `E1000`/`VirtIO-Net`/`RTL8821CE`/`NetVSC`, cache de sessão BearSSL userland e áudio baixa latência com seqlock). Validado em host (`sdk-check`, `test-sdk-native-v1`, `test-capylang-host-v1`, `test`, `audio-selftest`, `layout-audit`, `version-audit`), QEMU/KVM (`smoke-x64-qemu-capylang`, `smoke-x64-qemu-antifreeze-container`) e VMware Workstation (`smoke-x64-vmware-capylang-container`, `smoke-x64-vmware-capylang-bench-games`, `smoke-x64-vmware-antifreeze-container`, `smoke-x64-vmware-compositor-60fps`).
[Evidência Etapa 16](../../operations/etapa16-native-ecosystem-sdk-perf-20261215.md).

**Release 0.16.0+20261213 (2026-12-13 — Etapa 14):** atualiza o pin de produção
para `CapyUI v2.29.0` (`org.capyos.ui.desktop-session` e `org.capyos.ui.widget-core`,
preservando as ABIs `capy-ui-desktop-session v1` e `capy-ui-widget v2.22`),
adicionando a aba **Containers** (`TASK_MANAGER_VIEW_CONTAINERS`), banner de
reservas QoS de Core/Desktop, marcação `Tier 1` do shell e fluxo de Forçar
Encerramento (`Ctrl+Alt+Esc` / `KEY_FORCE_QUIT`). No `CapyOS`, introduz isolamento
por aplicativo `capy-container-v1` com cotas de RAM/CPU/FDs/janelas, reserva física
obrigatória de PMM para `Tier 0` (Core) e `Tier 1` (Desktop), `capy_mmap`/`capy_munmap`/`capy_brk`/`capy_kill`
em `capylibc`, escalonamento SMP x86-64 com APs em Ring-3 e OOM seletivo. Todos os
demais pins (`CapyBrowser v0.8.0`, `CapyCodecs v0.2.0`, `CapyAI v0.3.1`,
`CapyAgent v0.1.0`, `CapyLang v0.1.13`, `CapyBenchmark v0.0.12`) permanecem
inalterados. Validado em host (`make test` com ASan/UBSan + `test-container-quotas` +
`test-smp-scheduler`), QEMU/KVM e VMware Workstation 26.0.1 (`smoke-x64-vmware-antifreeze-container` +
`smoke-x64-vmware-smp-stress`).
[Notas 0.16.0+20261213](../../releases/capyos-0.16.0+20261213.md) |
[Evidência Etapa 14](../../operations/etapa14-containers-antifreeze-20261213.md).

**Release 0.15.0+20261210 (2026-12-10 — Etapa 12B):** atualiza os pins de
produção para `CapyBrowser v0.8.0` e `CapyCodecs v0.2.0`, habilitando CSS externo
progressivo no runtime `capygfx`, imagens reais PNG/JPEG/BMP/QOI/ICO/**GIF** e
`data:image/<tipo>;base64` até `1024x1024`, playback nativo de `<video>`
(`MJPEG`, `AVI-MJPEG`, `Y4M`, `GIF animado`) com poster/Play-Pause, e expansão
do `CapyJS` (`querySelector`, `createElement`, `appendChild`, `className`, `.length`,
`video.play()`/`pause()`/`paused`). Todos os demais pins (`CapyUI v2.28.0`,
`CapyAI v0.3.1`, `CapyAgent v0.1.0`, `CapyLang v0.1.13`, `CapyBenchmark v0.0.12`)
permanecem inalterados. Validado com `make test-browser-media`, QEMU e VMware
Workstation 26.0.1 (`[smoke] browser-media ready` + `[smoke] browser-js-dom ready`).
[Notas 0.15.0+20261210](../../releases/capyos-0.15.0+20261210.md) |
[Evidência Etapa 12B](../../operations/etapa12b-browser-rich-media-video-20261210.md).

**Release 0.14.0+20261210 (2026-12-10 — Etapa 12):** atualiza o pin de produção
para `CapyBrowser v0.7.0`, introduzindo a engine JavaScript sandboxed **CapyJS**
(`src/js/`, C11 freestanding, zero syscalls diretas) e a bridge versionada
`capy-js-dom-bridge` ABI v1 (`CAPY_JS_DOM_BRIDGE_ABI_VERSION == 1`) sobre
o pipeline gráfico (`capy_page_render_with_js` em `capygfx` / `browser_pipeline`),
validados em host ASan/UBSan (`make test-browser-js-dom`), QEMU e VMware Workstation
26.0.1 (`make smoke-x64-vmware-browser-js-dom`). Todos os demais pins
(`CapyUI v2.28.0`, `CapyAI v0.3.1`, `CapyAgent v0.1.0`, `CapyCodecs v0.1.1`,
`CapyLang v0.1.13`, `CapyBenchmark v0.0.12`) permanecem inalterados.
[Notas 0.14.0+20261210](../../releases/capyos-0.14.0+20261210.md) |
[Evidência Etapa 12](../../operations/etapa12-capyjs-sandbox-20261210.md).

**Release candidata 0.13.0+20261209 (2026-12-09):** atualiza os pins de
produção para `CapyUI v2.28.0` (`org.capyos.ui.desktop-session` e
`org.capyos.ui.widget-core` com ABIs `capy-ui-desktop-session v1` e
`capy-ui-widget v2.22` preservadas) e `CapyAI v0.3.1` (`selector-full-v2`,
`delivery-manifest` e melhorias em `capy_ai_slots.c` preservando `capy-ai-core`
major `0`), além de entregar CapyFS v3 (`CPY3` com árvore Merkle e migração
`v2 -> v3`) e Etapa 11B/11C/11D (AML ACPI, EC, bateria/AC/thermal no tray e
ACPI S3 Suspend-to-RAM/Resume com restauração PCI BAR5/AHCI em QEMU/OVMF).
O token `capyos-base-v3` (época `1`, revisão `2`, snapshot `modules-capyos-base-v3-r2`)
conserva os payloads assinados `CapyUI 2.27.0` e `CapyAI 0.2.2` em `capypkg`
até publicação/assinatura offline de `r3`, enquanto os builds `CapyOS`
0.13.0+20261209 consomem `CapyUI v2.28.0` e `CapyAI v0.3.1` diretamente via
`release_siblings.env` (e os pacotes atualizados `CapyUI v2.28.0` e
`CapyAI v0.3.1` estão publicados em seus respectivos repositórios). Os demais
repositórios irmãos (`CapyAgent v0.1.0`, `CapyBrowser v0.6.8`, `CapyCodecs v0.1.1`,
`CapyLang v0.1.13`, `CapyBenchmark v0.0.12`) preservam suas tags e ABIs.
[Notas 0.13.0+20261209](../../releases/capyos-0.13.0+20261209.md) |
[Evidência 11D S3](../../operations/etapa11d-acpi-s3-suspend-20261209.md).

**Release candidata 0.12.1+20261202 (2026-12-02):** corrige o impasse no acesso ao
disco durante a entrega verificada dos pesos e limita cada transferencia
protegida a um bloco CapyFS. Vale o mesmo catalogo CapyAI e a mesma ABI.
[Notas 0.12.1+20261202](../../releases/capyos-0.12.1+20261202.md)

**Release 0.12.0+20261202 (2026-12-02):** CapyOS usa o encoder nativo
e o catálogo do CapyAI v0.3.0. A entrega autenticada dos pesos usa uma origem
HTTPS dedicada após a instalação ou atualização A/B. O índice de módulos
assinado conserva o artefato compatível `org.capyos.ai.assistant` 0.2.2.
[Notas 0.12.0+20261202](../../releases/capyos-0.12.0+20261202.md)

**Release 0.11.5+20261130 (2026-11-30):** somente `CapyOS` alterado para
entregar compatibilidade completa em Hyper-V Geração 2 (boot UEFI pós-`ExitBootServices`,
`VMBus`, `StorVSC`, `NetVSC`/RNDIS com normalização `WinNAT`, `SynthHID`, relógio UEFI/RTC,
`capy wizard` e preparo automático de DHCP/rede) e mapeamento BAR64 NVMe para hardware Intel,
com suíte unitária Hyper-V/UEFI/RTC/SNP vinculada ao `make test`.
Nenhuma ABI, layout de handoff, catálogo de módulos, pino de repositório irmão (`CapyUI v2.27.0`,
`CapyCodecs v0.1.1`) ou âncora Ed25519 muda.
[Notas 0.11.5+20261130](../../releases/capyos-0.11.5+20261130.md) |
[Evidência Gen2](../../operations/hyperv-gen2-desktop-rede-20261129.md).

**Release publicada em 2026-11-17:** `0.11.4+20261117` entregou a fatia 11A (ACPI validada,
PM timer real e `power-status`), promovida como Latest imutável de 12 assets após ciclo A/B
em quatro boots VMware. [Evidência 0.11.4](../../releases/capyos-0.11.4+20261117.md).
VMware continua sendo a plataforma oficial de release; Hyper-V Gen2 compartilha a matriz de validação.
[Validação Intel e Hyper-V da branch](../../operations/intel-hyperv-baseline-20261119.md).

**Checkpoint local 2026-11-17 — Etapa 11A:** somente CapyOS alterado:
descoberta ACPI validada, PM timer e `power-status`, aceitos em QEMU e VMware.
Nenhuma ABI, layout de handoff, pacote, versao publicada, pin ou ancora mudou.
CapyUI nao recebe provider de bateria nesta fatia; os criterios completos da
Etapa 11 permanecem abertos. [Evidencia](../../operations/etapa11-acpi-power-20261117.md).

**Release coordenada 2026-10-04:** CapyOS `0.11.3+20261004` consome os tags
`CapyUI v2.27.0` e `CapyCodecs v0.1.1`. Os demais pins ficam inalterados.
`capy-codec-audio` v1, desktop-session v1, widget v2.22 e `capyos-base` v3
permanecem compativeis. O limite de PCM decodificado passa a 40 MiB, heap do
kernel a 96 MiB e reserva UEFI a 128 MiB; entradas de audio continuam limitadas
a 8 MiB. As musicas OGG instaladas ficam abaixo do limite por arquivo do CapyFS.
Historico 0.11.1: instalacao Full/desktop/persistencia passou em QEMU e VMware para o artefato de
desenvolvimento. A ISO final tambem passou Full/desktop/persistencia no VMware
(`9e7ac7f6ce08`), e a promocao assinada dos 12 assets passou (`37225241587`).
O A/B publico com predecessor 0.10.0 falhou ao persistir o kernel verificado:
7.400.072 bytes excedem 4.243.456 bytes por arquivo do CapyFS legado. Nenhum
update foi aplicado. Instalacao nova validada; migracao antiga ainda nao aceita.

O snapshot publicado `modules-capyos-base-v3-r2` tem revisao de publicacao 2,
sem mudar token `capyos-base-v3`, envelope v2 ou epoca de assinatura 1. O catalogo
tem 10 pacotes e resolve 8 known-good, incluindo `org.capyos.codecs.audio-wav`
0.1.1 (WAV/Vorbis). CapyLang e CapyBenchmark continuam fora do resolved set.
Os payloads sao os bytes publicados pinados por SHA-256/tamanho; nao sao
reempacotados. O snapshot imutavel anterior permanece intacto.

A tag 0.11.0 foi retida sem release: seu kernel excedeu o limite de 8 MiB do
atualizador. A 0.11.1 reduz somente as copias musicais para Vorbis q0;
taxa/duracao/estereo, WAVs originais e PCM do boot sao preservados. Nenhuma
politica de tamanho, assinatura ou confianca foi relaxada.

**Status:** autoritativo; **revisao atual:** 2026-12-28, CapyOS
`0.16.2+20261228` (stable pré-1.0, Etapas 14–16 entregues e Etapa 16B ativa), com
`CapyAgent 0.1.0`, `CapyUI 0.29.1-alpha`, `CapyBrowser 0.8.3`, `CapyCodecs 0.2.3`,
`CapyAI 0.3.1`, `CapyLang 0.2.0`, `CapyBenchmark 0.0.13` e `capyos-base-v3-r2`.
**Sincronização:** acompanha a versão do CapyOS core em `VERSION.yaml` e `tools/scripts/release_siblings.env`.

**Aceite de migracao 2026-10-04:** run VMware `8e6cdbede301`, predecessor publico
0.10.0 -> copia offline com ponte assinada 0.11.2 -> full 0.11.3 por HTTPS;
cinco boots, rollback/reaplicacao/cache/confirmacao/recusa da mesma versao.
Original/DATA/ESP/GPT/kernel confirmado preservados no bootstrap. Nenhuma ABI,
pin, ancora ou release imutavel mudou.
[Limites e evidencia](../../operations/signed-offline-recovery.md).

**Release atual:** `0.11.3+20261004`, com ponte OTA `0.11.2` e cache
segmentado privado do update-agent. Nao altera CapyFS v2, ABI, pins, epoca ou
ancoras de confianca. A imagem completa preserva as tres musicas; somente a
ponte adia novos presets. Host e A/B QEMU passaram; a ISO local completa passou
QEMU e VMware Full/desktop/musicas/persistencia (`c9e5f1abbff9`, guard intacto).
CI `37234552890`, artefatos `37235177730` e promocao `37235892015` passaram;
14 assets publicos e assinaturas verificados. ISO publicada aprovada no VMware
(`e6f2c525aeea`, Full/desktop/presets/persistencia, guard intacto). Migracao A/B
de producao ainda aberta: o predecessor requer manutencao para editar sua rota
root-owned; o primeiro run parou antes do fetch. O predecessor tambem nao
persiste manutencao e seu editor nao comporta a linha completa da assinatura.
[Hashes e evidencias da release](../../releases/capyos-0.11.3+20261004.md).

**Checkpoint local 2026-10-01 (não publicado):** CapyUI `2.26.0` acrescenta
medidores PCM estéreo usando a API aditiva `audio_service_get_app_levels` do
kernel desta branch. CapyCodecs permanece `0.1.1`; estruturas de status e ABIs
de pacote desktop/widget são preservadas. Os pins publicados abaixo não mudam.
[Saída USB validada](../../operations/usb-output-validation-20261001.md) supera
a pendência de transporte USB abaixo; preparação concorrente também passou
([evidência](../../operations/audio-prepare-validation-20261001.md)).
**Aceite local renovado em 2026-10-02:** medidores/playlist e áudio real passaram
em QEMU HDA/AC97/USB e em dois boots VMware após correções de rota/ganho e
startup/drain HDA. Testes completos, sanitizadores e validações dos produtores
passaram. [Evidências atuais](../../operations/etapa10-acceptance-20261002.md).
Etapa 10 concluída localmente; os checkpoints anteriores abaixo são históricos.
As versões publicadas/known-good não são promovidas por este aceite de branch.

**Checkpoint local Etapa 10 (2026-09-29, não publicado):** CapyCodecs `0.1.1`
adiciona Ogg/Vorbis limitado à API genérica de áudio v1; CapyUI `2.25.1` adiciona
roteamento `.ogg` ao Media Player sem mudar ABI de desktop/widget. O consumo
build-time deste checkpoint exige ambos os siblings nessas versões. A tabela
known-good publicada abaixo não é promovida por esse teste local. Decode Ogg e
EOF passaram no QEMU/HDA e VMware/HDA; áudio capturado foi verificado no QEMU.
Ver [evidência Ogg](../../operations/audio-ogg-validation-20260929.md), incluindo
playlist gráfica Ogg/WAV aprovada em QEMU/HDA e VMware/HDA. USB Audio,
concorrência de decode e demais gates finais da Etapa 10 seguem abertos.
**Atualizacao 0.10.0-alpha.1 (2026-09-03):** introduz resolve-at-publish
assinado, component-index v2, índice oficial com token/época/hash, pkgd/CLI,
Software Center, instalação atômica e SDK. CapyLang e CapyBenchmark continuam
fora do conjunto known-good resolvido; a stable pública não é alterada.
**Atualizacao 0.9.2 (2026-08-26):** CapyOS
`0.9.2+20260826` preserva `capyos-base` v3, `capyos-package-apply` v1,
handoff interno v10 e todos os pins de repositorios irmaos. O patch adiciona o
gate A/B de producao sobre a ISO `0.9.1` publicada e assets Latest publicos,
sem chave privada/flags lab, com ordem rollback-then-confirm compativel com
anti-downgrade. Tambem endurece E1000/DHCP e o transporte do updater para o
runtime VMware real, sem alterar ABI nem contrato cross-repo. Os gates lab
A/B VMware e QEMU/OVMF passaram em quatro boots, o `release-check` oficial
passou, a release foi promovida como Latest imutavel e o gate VMware de
producao passou no run `d87affe8b077`. A Etapa 8 esta concluida; o KAT externo
do signer segue como condicao de integracao da Etapa 9.
**Atualizacao 0.9.1 (2026-08-25):** CapyOS
`0.9.1+20260825` preserva `capyos-base` v3, `capyos-package-apply` v1,
handoff interno v10 e todos os pins de repositorios irmaos. O patch automatiza
o gate VMware do instalador sem UART/COM1, endurece o wizard multi-disco e a
promocao assinada/imutavel; nao altera ABI nem contrato cross-repo. O estado e
de candidato ate os gates do mesmo artefato e a publicacao aceitarem.
**Atualizacao 0.9.0 (2026-08-21):** CapyOS
`0.9.0+20260821` promove o canal para stable mantendo `capyos-base` v3,
`capyos-package-apply` v1, handoff interno v10 e todos os pins de repos irmaos.
A mudanca consolida a trilha UEFI/GPT x86_64 com instalador seguro em VMs sem
COM1, deteccao serial fail-closed e publicacao com integridade SHA-256. Os
materiais Ed25519 e o `latest.ini` de produção permanecem pendentes; a Etapa 8
continua ativa.
Nao ha mudanca de ABI nem de contrato cross-repo.
**Atualizacao alpha.320 (2026-07-30):** CapyOS
`0.8.0-alpha.320+20260730` preserva `capyos-base` v3,
`capyos-package-apply` v1 e handoff interno v10. O pin CapyUI avança de `2.24.1`
para `2.24.2` como patch exclusivo de supply chain, sem alteração de
`capy-ui-widget` v2.22, desktop-session v1 ou schema 7; os demais pins externos
permanecem inalterados. A
regressao de boot da `alpha.319` foi causada pela red zone no loader UEFI; a
correcao usa uma pilha real sem red zone, valida/copia/compara o ELF e recarrega
a GDT. Dois ciclos KVM focados passaram (quatro boots com persistencia) e o smoke
oficial ISO KVM passou com instalacao, boot do disco e persistencia
(`marker:persist-ok`). O smoke CLI TCG tambem passou em 86,2 s, com dois boots e
persistencia. O smoke ISO TCG oficial, o update A/B e os gates VMware ainda nao
foram executados; a Etapa 8 continua aberta em 7/16. O indice imutavel da release
declara exatamente nove modulos; a verificacao remota de URL, tamanho e SHA-256
fica pendente ate a publicacao dos assets. Ver
[`compatibility-audit-2026-07-30-alpha320.md`](compatibility-audit-2026-07-30-alpha320.md).
**Atualizacao alpha.319 (2026-07-28):** CapyOS
`0.8.0-alpha.319+20260728` foi mantida como candidato **nao promovido**:
entregou o gate do ciclo A/B assinado, mas a primeira execucao real expos uma regressao de boot do
kernel (`#UD` antes do primeiro marker de `kernel_main64`), reproduzida tambem por
`make smoke-x64-cli` na build oficial. A Etapa 8 continua aberta; ver
[`compatibility-audit-2026-07-28-alpha319.md`](compatibility-audit-2026-07-28-alpha319.md).
Do ponto de vista de contrato, `0.8.0-alpha.319+20260728` preserva `capyos-base` v3, o handoff
interno v10 e todos os pins externos. O ciclo A/B assinado passa a ser provado
por gate automatizado no track oficial (`smoke-x64-vmware-update-ab`), com
preflight QEMU e contrato host dentro de `release-check`. A âncora de confiança
do manifesto ganha um override exclusivo de laboratório
(`CAPYOS_UPDATE_LAB_TRUST_KEY_HEX`), fail-closed e recusado por `iso-uefi` e
`release-check`; a chave de produção pinada em `update_agent_parse.c` permanece
inalterada e continua sendo a única aceita por qualquer artefato publicável.
Aditivo interno: `x64_storage_runtime_current_boot_attempt` e
`x64_storage_boot_provider_reason_label`. Nenhum contrato externo mudou.
**Atualizacao alpha.318 (2026-07-27):** CapyOS
`0.8.0-alpha.318+20260727` preserva `capyos-base` v3 e o handoff interno v10 sem
acrescentar campos. Habilita o apply A/B persistente: `boot_slot_store_arm`
publica exatamente uma tentativa durável vinculada a lease e à geração do
staging, o updater grava o payload já verificado no slot inativo, confirma saúde
pela geração do token de handoff e reporta o rollback aplicado pelo loader.
`-60` deixa de ser recusa incondicional e passa a significar transição
persistente não comprovável. A auditoria também corrige duas afirmações obsoletas
do snapshot `alpha.317`: o flush durável nativo existe (NVMe `FLUSH`, AHCI/ATA
`FLUSH CACHE`/`EXT`) e o loader já consome o slot-control. Nenhum contrato
externo ou pin de sibling mudou.
**Atualizacao alpha.317 (2026-07-20):** CapyOS
`0.8.0-alpha.317+20260720` preserva `capyos-base` v3 e introduz apenas o handoff
UEFI-kernel interno v9 append-only, com prefixo v8 congelado, identidade GPT
estrita/legada e fundação A/B ainda fail-closed. Nenhum contrato externo ou pin
de sibling mudou.
**Atualizacao alpha.316 (2026-07-20):** CapyOS
`0.8.0-alpha.316+20260720` integra CapyAI `0.2.1`; o `capy-ai-core` artifact v0
permanece ABI-compativel e passa a ser publicado com split sem leakage e gate
massivo de comando/risco. CapyUI `2.24.1`, CapyBrowser `0.6.7` e demais pins
permanecem inalterados.
**Atualizacao alpha.315 (2026-07-15):** CapyOS
`0.8.0-alpha.315+20260715`, CapyBrowser `0.6.7`, CapyUI `2.24.1` e
CapyAI `0.2.0` formam o conjunto pinado. O instalador exige alvo/ERASE e
preflight antes do wipe; first boot e desktop foram endurecidos; workers nao
herdam principal; o updater autenticado continua fail-closed para apply; as
ABIs `capy-ui-widget` 2.22, desktop-session v1 e `capy-ai-core` artifact v0
permanecem inalteradas.
**Última auditoria datada (`alpha.320`):** [`compatibility-audit-2026-07-30-alpha320.md`](compatibility-audit-2026-07-30-alpha320.md).
**Auditoria anterior (`alpha.319`):** [`compatibility-audit-2026-07-28-alpha319.md`](compatibility-audit-2026-07-28-alpha319.md).
**Auditoria anterior (`alpha.318`):** [`compatibility-audit-2026-07-27-alpha318.md`](compatibility-audit-2026-07-27-alpha318.md).
**Auditoria anterior (`alpha.317`):** [`compatibility-audit-2026-07-20-alpha317.md`](compatibility-audit-2026-07-20-alpha317.md). Corrigida pela auditoria `alpha.318` nos pontos de flush durável e consumo UEFI.
**Auditoria anterior (`alpha.316`):** [`compatibility-audit-2026-07-20.md`](compatibility-audit-2026-07-20.md).
**Auditoria anterior (`alpha.315`):** [`compatibility-audit-2026-07-15.md`](compatibility-audit-2026-07-15.md).
**Auditoria histórica `alpha.265`:** [`compatibility-audit-2026-06-11.md`](compatibility-audit-2026-06-11.md). Preservada apenas como snapshot historico.
**Auditoria anterior (snapshot histórico):** [`compatibility-audit-2026-05-23.md`](compatibility-audit-2026-05-23.md).

Esta matriz pina as versões mínimas que o CapyOS core suporta para cada
projeto desacoplado. Atualize esta tabela junto com qualquer release de
core que mude ABIs, contratos de manifest, política de assinatura ou
política de instalação modular.

## 1. Versões coordenadas

| Repositório | Versão atual local | ABI declarada | Versão mínima compatível com CapyOS core | Versão máxima testada |
|---|---|---|---|---|
| `CapyOS` | `0.16.2+20261228` | `capyos-base` v3 + `capyos-package-apply` v1 + `capy-compositor-v2` + `sdk-capyos-v1` | — (autoritativo) | — |
| `CapyAgent` | `0.1.0` | `capy-agent-component-index` v2; resolver publish-time SemVer/ABI/known-good e signer KAT externo | `0.1.0` | `0.1.0` |
| `CapyBrowser` | `0.8.3` | `capy-browser-core` v1 (URL/HTML5/CSS3/layout/DL/forms/download/session + `CAPY_DL_VIDEO` + DevTools) + `capy-js-dom-bridge` v1 (`CapyJS 2.0`); build desktop portátil sem lógica site-specific | `0.8.3` | `0.8.3` |
| `CapyCodecs` | `0.2.3` | `capy-codec-image` v2 (BMP/PNG/JPEG/QOI/ICO/GIF/WebP anim) + `capy-codec-audio` v1 (WAV/OGG-Vorbis/FLAC/WebM-Vorbis) + `capy-codec-video` v1 (Y4M/MJPEG/AVI-MJPEG/GIF anim/fMP4/VP9 Perfis 0–3/AV1 Fase 1–2) | `0.2.3` | `0.2.3` |
| `CapyUI` | `0.29.1-alpha` | `capy-ui-widget` v2.22 + `capy-ui-desktop-session` v1 (`Águas do Brasil`, papel de parede dinâmico, `Tier 1` Force-Quit/Containers e colheita limpa de apps) | `0.29.1-alpha` | `0.29.1-alpha` |
| `CapyAI` | `0.3.1` | `capy-ai-core` artifact v0; FunctionGemma `selector-full-v2`, `TaskPlan v1` e pacote `org.capyos.ai.assistant` | `0.3.1` | `0.3.1` |
| `CapyLang` | `0.2.0` | `capy-lang-host` v1 (VM C11 freestanding em container `Tier 2`, BLAKE3-128, 19 imports sandboxed e `--abi-version 1`) | `0.2.0` | `0.2.0` |
| `CapyBenchmark` | `0.0.13` | `capy-benchmark-report` v1 com coletor nativo `capy_benchmark_collector` e baselines 1.0 | `0.0.13` | `0.0.13` |

> **Regra de pinagem:** "versão mínima compatível" só conta quando o
> repositório externo entrega contrato versionado, runner host, testes
> golden, limites declarados, modelo de erro e adaptador CapyOS na etapa
> correspondente. Repositórios marcados `n/a` não têm ABI ativa ainda
> e não devem ser instalados como módulo remoto em produção até a etapa
> abrir; instalações `--unsigned` em laboratório são permitidas para
> desenvolvimento mas nunca promovidas a release.

## 2. ABI naming (canonical)

Mantém alinhamento com [`modular-installation-architecture.md`](modular-installation-architecture.md)
e usa nomes de ABI em vez de nomes de repositório. Componentes
instaláveis devem declarar `required_abis` por nome.

| ABI name | Dono | Versão atual | Aceitação no adapter |
|---|---|---|---|
| `capyos-base` | CapyOS | v3 | implícito; sempre presente no runtime |
| `capyos-package-apply` | CapyOS | v1 | implícito; aplicação de pacote |
| `capy-agent-component-index` | CapyAgent | v2 | extensão aditiva com ABI/range/known-good; resolver publica plano determinístico; índice oficial é verificado fail-closed pelo CapyOS |
| `capy-codec-image` | CapyCodecs | v2 | decodificação de imagem (aditiva sobre v1: per-call limits, detect/generic decode, metadata query, QOI, GIF87a/89a LZW) |
| `capy-codec-audio` | CapyCodecs | v1 | WAV/OGG-Vorbis com limites de entrada e PCM, integrado ao player e publicado em `org.capyos.codecs.audio-wav` |
| `capy-codec-video` | CapyCodecs | v1 | Y4M, MJPEG, AVI-MJPEG e GIF animado em `0.2.0`; expansão aditiva para streaming incremental/Range fMP4/WebM (`H.264/VP8/VP9/AAC/Opus/Vorbis`) na Etapa 16B |
| `capy-browser-core` | CapyBrowser | v1 + trilha aditiva v2+ (`0.8.0+`) | core portátil sem código site-specific (URL, HTML-to-text, HTML/CSS/layout/DL + `CAPY_DL_VIDEO`); v2+ adiciona HTML5 tree builder, CSS3 Flexbox/Grid/Vars, arenas `capy_mmap` e hooks de origem/clipboard/IME/MediaSource |
| `capy-js-dom-bridge` | CapyBrowser | v1 (`0.7.0+`) | execução JS sandboxed sem syscalls diretas (`capy_page_render_with_js`, capability bitmask, budgets); evolução ES6+/TS-compat (`CapyJS 2.0`) e Web APIs produtivas na Etapa 16B |
| `capy-ui-widget` | CapyUI | v2.22 (display-list schema v7; v1.x LTS preservado no sister) | Etapa 4/15 consome `CapyUI/src/widget/capy_display_list.h` via adapter CapyOS-side + compositor `capy-compositor-v2` |
| `capy-ui-desktop-session` | CapyUI | v1 (`0.29.1-alpha`) | aceita via capypkg `org.capyos.ui.desktop-session`; `Águas do Brasil`, troca de papel de parede, `Tier 1` Containers/Force-Quit, colheita limpa de órfãos e redirecionamento de input/clipboard/IME para janelas ring-3 |
| `capy-ai-core` | CapyAI | artifact v0 (`0.3.1`) | core/modelo reproduzível `selector-full-v2` + `TaskPlan v1` com entrega paralela dos 149 chunks; pacote `org.capyos.ai.assistant` |
| `capy-lang-host` | CapyLang + CapyOS | v1 (`0.2.0`) | VM C11 freestanding integrada na Etapa 16 em containers `Tier 2` com `Snake`/`Asteroids` |
| `capy-benchmark-report` | CapyBenchmark | v1 (`0.0.13`) | integrado na Etapa 16–17 com coletor nativo `capy_benchmark_collector` e baselines 1.0 |

Bumps de ABI devem ser aditivos até que a etapa permita uma migração
breaking explícita.

## 3. Política de release por repositório

| Repositório | Política de versionamento | Política de tag | Política de assinatura |
|---|---|---|---|
| `CapyOS` | `0.16.0+20261213` (stable extended) | `v<major>.<minor>.<patch>+<YYYYMMDD>` | assinada e imutavel; carga ELF em disco via `CapyFS v3` cifrado e staging OTA em streaming sem teto monolitico de 8 MiB |
| `CapyAgent` | semver `MAJOR.MINOR.PATCH` | `v<x>.<y>.<z>` | assinatura Ed25519 obrigatória no payload do adapter; **signer publicado host-side em `0.0.7` (`src/signer/`); verifier CapyOS-side registrado via `capypkg_set_signature_verifier` (alpha.276), KAT host-validado e trust anchor de producao publicado na CapyOS `0.9.1`; KAT externo do signer pendente** |
| `CapyBrowser` | semver `MAJOR.MINOR.PATCH` | `v<x>.<y>.<z>`; `v0.6.0` publica `org.capyos.browser.text` para Etapa 6 | assinatura obrigatoria quando o fluxo signed for promovido; laboratorio segue `--unsigned` |
| `CapyCodecs` | semver `MAJOR.MINOR.PATCH` | `v<x>.<y>.<z>` | será obrigatória quando entrar como pacote |
| `CapyUI` | semver `MAJOR.MINOR.PATCH` (versão 2.x ativa; absorveu desktop+window+apps em alpha.241; modules `widget-core` + `desktop-session`) | `v<x>.<y>.<z>` | será obrigatória quando entrar como pacote signed |
| `CapyAI` | semver `MAJOR.MINOR.PATCH`; modelo/pacote reproduzíveis | `v<x>.<y>.<z>` via workflow tag-triggered | assinatura obrigatória quando o pacote for promovido ao catálogo signed; laboratório não substitui trust anchor/KAT |
| `CapyLang` | semver `MAJOR.MINOR.PATCH` | `v<x>.<y>.<z>` | será obrigatória quando entrar como pacote |
| `CapyBenchmark` | semver `MAJOR.MINOR.PATCH` | `v<x>.<y>.<z>` | será obrigatória quando entrar como pacote |

## 4. Política de canal (`channel`)

| Canal | Uso | Quando usar |
|---|---|---|
| `stable` | release validado externamente | apenas quando o gate `release-check` aceita |
| `testing` | candidato a release | smokes oficiais aprovados |
| `experimental` | snapshot de feature | exclusivamente em VM de laboratório |
| `custom` | fonte do usuário | exige confirmação explícita; nunca default |

O repositório `stable` semeado por default no adapter
(`CAPYPKG_REPOS_FILE`) tem `require_signature=1`. Mudar isso é um
incidente; documente no `STATUS.md`.

## 5. Compatibilidade entre etapas e instalação modular

| Etapa | Componentes que podem ser instalados como módulo remoto | Componentes bloqueados |
|---|---|---|
| Etapa 3 (concluída em alpha.253) | apenas `org.capyos.ui.widget-core` e `org.capyos.ui.desktop-session` em `--unsigned` para validar o pipeline; nenhum em `signed` (verifier do CapyAgent ainda NULL) | demais |
| Etapa 4 (concluída em alpha.262) | mesmo escopo da Etapa 3 + adapter CapyOS-side para consumir `capy-ui-widget` v2.22 / display-list schema v7 do sister `CapyUI`; módulos remotos continuam em `--unsigned` durante o scaffolding | CapyCodecs (audio + image como módulo), CapyBrowser, CapyAgent assinado, CapyLang, CapyBenchmark |
| Etapas 5-7 (concluídas) | CapyUI widget/desktop, CapyCodecs image v2, CapyBrowser estático textual/gráfico e CapyAI `capy-ai-core` v0 / `org.capyos.ai.assistant` integrados por seams/adapters versionados | CapyLang, CapyBenchmark |
| Etapa 8 (concluída) | installer/update/release gate; `0.9.2` promovida como Latest imutável e ciclo A/B VMware público aprovado | CapyLang, CapyBenchmark |
| Etapa 9 (concluída) | package manager + SDK + ABI estável; `0.10.0+20260904` promovida como Latest imutável e ciclo A/B VMware público aprovado | CapyLang, CapyBenchmark |
| Etapa 10 (publicada, A/B legado aberto) | CapyCodecs audio 0.1.1 + CapyUI 2.27.0 | CapyLang, CapyBenchmark |
| Etapa 15 | `CapyDisplay 2.0` + `CapyUI` `Águas do Brasil` | — |
| Etapa 16 | `CapyLang v0.2.0` + `CapyBenchmark v0.0.13` + `sdk-capyos-v1` | — |
| Etapa 16B | `CapyBrowser` 1.0 autônomo + `CapyCodecs` streaming + entrega em disco `CapyFS v3` sem tetos de 8 MiB | lógica específica de site / dependência externa Linux-macOS-Windows |
| Etapa 17 | Hardening 1.0 + certificação multi-plataforma | — |

Antes de qualquer etapa abrir, módulos só podem ser instalados em
laboratório com `--unsigned` e sem expectativa de continuidade.

## 6. Garantias do core para instalação modular

Independentemente da etapa, o adapter `capypkg` garante:

- HTTPS obrigatório no transporte;
- SHA-256 obrigatório por payload, validado pelo adapter;
- `install_root` restrito a `/var/capypkg` ou `/opt/`;
- alfabeto restrito `[a-zA-Z0-9._-]` em `name` e `depends`;
- rejeição de bytes não-printable em todos os campos do manifest;
- fail-closed em `signature_required` sem trust anchor de publisher pinado (verifier Ed25519 registrado em alpha.276);
- staging em streaming sem execução de bytes do payload (removendo o antigo teto monolítico de `8 MiB` em `CAPYPKG_PAYLOAD_MAX`, OTA e `release_gate.py`, limitado apenas pela capacidade do filesystem/cota);
- audit trail completo via `[audit] [capypkg]` no klog;
- quotas de pacote, instalado, disponível e repositório aplicadas;
- ativação consultada por `kernel/module_gate.c` via marker
  `/var/capypkg/<canonical-name>/installed`.

## 7. Garantias dos repositórios externos

Cada repositório externo declara seu próprio contrato em
`docs/compatibility.md` (autoritativo em todos os repos). Em
`CapyCodecs` o arquivo raiz `docs/compatibility.md` consolida o
contrato; `docs/10-contracts/`, `docs/20-validation/`,
`docs/30-roadmap/` e `docs/40-implementation/` mantêm a referência
técnica detalhada (image ABI, validation strategy, roadmap). Os
requisitos comuns:

- runner host ou biblioteca testável fora do CapyOS;
- golden tests sob `tests/`;
- limites de memória, tempo e tamanho de entrada documentados;
- modelo de erro determinístico;
- nenhuma chamada direta a syscalls ou estruturas internas do CapyOS;
- ABI declarada com nome canônico (`capy-*`);
- `make package` que gera `<name>.bin` + `<name>.manifest` aceitos pelo
  parser `services/capypkg` (line-oriented `key=value`).

## 8. Processo de upgrade da matriz

Quando uma destas mudanças ocorrer, atualize esta tabela junto:

1. release de qualquer repositório externo que afete o adapter ou
   um contrato de integração;
2. bump de ABI declarada em qualquer header público;
3. mudança de política de assinatura ou de canal;
4. abertura ou fechamento de Etapa que envolva instalação modular;
5. abertura de nova ABI canônica.

Use o release do CapyOS core como pivot e ancore a nova matriz na
versão correspondente do `VERSION.yaml`.

## 9. Referência cruzada

- [`compatibility-audit-2026-07-30-alpha320.md`](compatibility-audit-2026-07-30-alpha320.md) (ultima auditoria cross-repo completa; a revisao alpha.321 preserva ABIs e pins)
- [`compatibility-audit-2026-07-28-alpha319.md`](compatibility-audit-2026-07-28-alpha319.md) (historico; alpha.319 implementou o gate A/B, mas nao foi promovida)
- [`compatibility-audit-2026-07-27-alpha318.md`](compatibility-audit-2026-07-27-alpha318.md) (histórico; alpha.318 + apply A/B persistente)
- [`compatibility-audit-2026-07-20-alpha317.md`](compatibility-audit-2026-07-20-alpha317.md) (histórico; alpha.317 + fundação A/B/handoff v9 internos, pins externos inalterados)
- [`compatibility-audit-2026-07-20.md`](compatibility-audit-2026-07-20.md) (histórico; alpha.316 + CapyAI 0.2.1)
- [`compatibility-audit-2026-07-15.md`](compatibility-audit-2026-07-15.md) (histórico; alpha.315 + CapyUI 2.24.1 + CapyAI 0.2.0)
- [`compatibility-audit-2026-06-11.md`](compatibility-audit-2026-06-11.md) (histórico; alpha.265 + CapyBrowser 0.6.0)
- [`compatibility-audit-2026-06-06.md`](compatibility-audit-2026-06-06.md) (historico; alpha.263 + CapyBrowser 0.5.0; addendum alpha.264 = fecho Etapa 5 / abertura Etapa 6, pins sister inalterados)
- [`compatibility-audit-2026-06-02.md`](compatibility-audit-2026-06-02.md) (hist?rico; lote coordenado de 7 repos ? alpha.262 + CapyUI 2.22.0 + CapyCodecs 0.0.7/image v2 + CapyLang 0.1.8 + CapyBrowser 0.3.0 + CapyAgent 0.0.7/signer + CapyBenchmark 0.0.7)
- [`compatibility-audit-2026-05-23.md`](compatibility-audit-2026-05-23.md) (snapshot histórico; inclui addenda alpha.260 de 2026-05-25 e a sincronização cross-repo de 2026-05-29)
- [`compatibility-audit-2026-05-22.md`](compatibility-audit-2026-05-22.md) (snapshot histórico)
- [`compatibility-audit-2026-05-21.md`](compatibility-audit-2026-05-21.md) (snapshot histórico)
- [`compatibility-audit-2026-05-20.md`](compatibility-audit-2026-05-20.md) (snapshot histórico)
- [`compatibility-audit-2026-05-19.md`](compatibility-audit-2026-05-19.md) (snapshot histórico)
- [`modular-installation-architecture.md`](modular-installation-architecture.md)
- [`capypkg-publisher-manifest-format.md`](capypkg-publisher-manifest-format.md)
- [`../../operations/manual-module-deploy-runbook.md`](../../operations/manual-module-deploy-runbook.md)
- [`tag-release-component-index.md`](tag-release-component-index.md)
- [`package-format-integration-contract.md`](package-format-integration-contract.md)
- [`external-core-repositories.md`](external-core-repositories.md)
- [`../../architecture/capypkg-adapter.md`](../../architecture/capypkg-adapter.md)
- [`../../../STATUS.md`](../../plans/STATUS.md)
