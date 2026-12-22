# Documentação do CapyOS

Índice principal da documentação ativa do projeto.

Escopo atual:

- nome oficial do sistema: `CapyOS`
- estágio atual: **alpha (abaixo da `1.0`)** em todos os pacotes, desktop, camada visual e aplicativos
- trilha suportada: `UEFI/GPT/x86_64` (100% autônomo)
- caminho validado: provisionamento/ISO UEFI + boot por HDD + login gráfico + desktop **Águas do Brasil** + CLI e persistência

## Estrutura

- `architecture/system-overview.md`
  - visão geral e diagrama Mermaid da arquitetura vigente (SMP, QoS, containers, CapyFS v3, compositor, input ABNT2/UTF-8, rede/TLS, ACPI e repositórios irmãos)
- `architecture/capyfs-v3-architecture.md`
  - estudo cientifico comparativo (NTFS, APFS, ZFS, Btrfs, XFS, bcachefs) e
    especificacao em disco do CapyFS v3 (`CPY3`): tamanhos de 64 bits, extents,
    Merkle B+Tree autenticada, `reflink` CoW, `fsck` com memoria limitada
    (`<= 256 KiB`), I/O em lotes de 64 KiB e migracao `v2 -> v3`
- `project-overview.md`
  - visao tecnica compacta do projeto, compatibilidade, funcionalidades,
    validacao e roadmap macro
- `architecture/capyui-shell-polish-v1.md`
  - polish visual, launcher, wallpaper, decoracao e tray avancado do CapyUI
    Shell v1 fechado
- `architecture/graphical-session-operational.md`
  - Etapa 2 da sessão gráfica operacional, frame pacing e próximos slices
- `setup/hyper-v.md`
  - guia operacional de VM Hyper-V Geracao 2 (VMBus, `StorVSC`, `NetVSC`, `SynthHID` e Default Switch)
- `operations/hyperv-gen2-baseline-runbook.md`
  - runbook e criterios de baseline e evidencias para Hyper-V Geracao 2
- `operations/hyperv-gen2-desktop-rede-20261129.md`
  - evidencia validada de instalacao Full via ISO, rede `NetVSC`/RNDIS, `StorVSC` e desktop no Hyper-V Gen2
- `operations/intel-hyperv-baseline-20261119.md`
  - validacao de NVMe 64-bit BAR e linha de base Intel + Hyper-V da branch
- `testing/boot-and-cli-validation.md`
  - roteiro de validacao do boot, login, CLI e persistencia
- `testing/pr-and-release-checklist.md`
  - checklist humano de PR/release que complementa os gates automaticos
    (`make test`, `make layout-audit`, `make release-check` e
    `make smoke-marker-policy-selftest` quando aplicavel)
- `security/release-signing.md`
  - procedimento operacional de assinatura Ed25519 de checksums de release,
    chave offline, publicacao e rotacao
- `legal/third-party-ui-assets.md`
  - origem e licencas dos icones e cursores de terceiros usados como base
    visual do CapyUI
- `reference/cli-reference.md`
  - referencia dos comandos do CapyCLI
- `operations/etapa11-acpi-power-20261117.md`
  - primeira entrega local da Etapa 11: descoberta ACPI, `power-status`,
    artefatos e evidencias QEMU/VMware; bateria/WiFi/S3 ainda pendentes
- `operations/update-from-github.md`
  - procedimento operacional do fetch remoto de manifestos assinados pelo
    `update-agent`
- `operations/release-ci-smoke-readiness.md`
  - gate publico de prontidao do smoke VMware oficial antes de ligar a VM real
- `operations/release-ci-smoke-evidence.md`
  - manifesto publico das evidencias pos-smoke VMware oficial
- `operations/release-ci-smoke-acceptance.md`
  - gate publico de aceitacao das evidencias pos-smoke VMware oficial
- `operations/release-ci-smoke-promotion.md`
  - gate publico de promocao pos-smoke VMware oficial
- `plans/historical/mvp-implementation-plan.md`
  - plano operacional histórico (era do MVP, até `alpha.93`)
- `plans/README.md`
  - indice de governanca dos planos ativos, historicos e experimentais
- `plans/historical/platform-hardening-plan.md`
  - histórico: fechamento da etapa de hardening da plataforma x64
- `plans/historical/browser-status-roadmap.md`
  - histórico do programa de navegador legado; a estratégia ativa passou a
    ser o CapyBrowser desacoplado (`CapyBrowse Text` na Etapa 6, browser
    gráfico na Etapa 7) — ver o master-plan §9-§10
- `screenshots/README.md`
  - politica de snapshots visuais do sistema por versao alpha/beta/stable
- `plans/historical/source-organization-roadmap.md`
  - histórico: roadmap de redução de monolitos e organização de pastas; as
    regras vigentes estão em `architecture/source-layout.md`
- `architecture/source-layout.md`
  - regras oficiais de organizacao de codigo e uso de `make layout-audit`
- `architecture/decoupled-development-contracts.md`
  - politica para desenvolver CapyLang, browser core, package format, widgets,
    codecs e benchmarks fora do sistema base sem quebrar a integracao futura
- `architecture/capypkg-adapter.md`
  - design, fronteiras de seguranca e API do adaptador `services/capypkg`
    para receber pacotes Capy remotos verificados via `capysh`
- `reference/integration/README.md`
  - indice dos contratos de integracao de projetos desacoplados
- `reference/integration/external-core-repositories.md`
  - registro de ownership externo e snapshots migrados para repos core
- `reference/integration/tag-release-component-index.md`
  - contrato alpha para instalação/update modular por tag release, sha256 e ABI
- `reference/integration/compatibility-matrix.md`
  - matriz autoritativa de versões pinadas e ABIs cross-repo
- `reference/integration/capypkg-publisher-manifest-format.md`
  - formato canônico do manifest line-oriented consumido pelo adapter in-tree
- `reference/integration/compatibility-audit-2026-07-30-alpha320.md`
  - auditoria cross-repo vigente para CapyOS alpha.320; boot/instalacao KVM
    e smoke CLI TCG confirmados, Etapa 8 ainda aberta e gates ISO TCG
    oficial/VMware/publicacao pendentes; snapshots anteriores ficam no mesmo
    diretório como histórico encadeado
- `operations/manual-module-deploy-runbook.md`
  - runbook de deploy manual de módulos remotos durante a instalação do core
- `operations/etapa-10-audio-development.md`
  - checkpoint de desenvolvimento da Etapa 10 (Intel HDA, mixer, serviço de
    áudio, fronteira FP, gates QEMU/VMware de laboratório); evidência de
    desenvolvimento na branch `feature/etapa-10-audio-multimedia`, não aceite
    de release
- `architecture/libcapy-net-http-hardening.md`
  - contrato de seguranca do request-target HTTP em `libcapy-net`
- `architecture/libcapy-tls-userland-contract.md`
  - contrato da API TLS userland fail-closed de F4
- `architecture/libcapy-net-https-fail-closed.md`
  - contrato do adaptador HTTPS fail-closed em `libcapy-net`
- `architecture/libcapy-tls-hostname-contract.md`
  - contrato de hostname da fronteira TLS userland
- `architecture/libcapy-tls-peer-verification-contract.md`
  - contrato de peer verification obrigatório em `libcapy-tls`
- `architecture/libcapy-tls-timeout-contract.md`
  - contrato da janela de timeout em `libcapy-tls`
- `architecture/libcapy-tls-config-snapshot.md`
  - snapshot interno de configuração efetiva em `libcapy-tls`
- `architecture/libcapy-tls-context-prep.md`
  - contexto interno preparado em `libcapy-tls`
- `architecture/libcapy-tls-context-lifecycle.md`
  - ciclo de vida interno do contexto em `libcapy-tls`
- `architecture/libcapy-tls-context-slot.md`
  - slot interno gerenciado de contexto em `libcapy-tls`
- `architecture/libcapy-tls-connect-slot.md`
  - conexão TLS fail-closed usando slot gerenciado
- `architecture/libcapy-tls-backend-stub.md`
  - backend stub fail-closed em `libcapy-tls`
- `architecture/libcapy-tls-backend-state.md`
  - estado interno de backend em `libcapy-tls`
- `architecture/libcapy-tls-backend-plan.md`
  - plano interno fail-closed do backend BearSSL userland em `libcapy-tls`
- `architecture/libcapy-tls-bearssl-state.md`
  - estado BearSSL userland reservado metadata-only em `libcapy-tls`
- `architecture/libcapy-tls-bearssl-adapter.md`
  - adaptador BearSSL userland metadata-only em `libcapy-tls`
- `architecture/libcapy-tls-trust-metadata.md`
  - metadados de trust anchors em `libcapy-tls`
- `architecture/libcapy-tls-trust-source.md`
  - fonte e bundle userland metadata-only de trust anchors em `libcapy-tls`
- `architecture/kernel-tls-hostname-contract.md`
  - contrato de hostname do TLS kernel-side legado
- `architecture/tls-hostname-shared-policy.md`
  - política compartilhada de hostname TLS entre kernel e userland
- `architecture/etapa-3-driver-foundation-plan.md`
  - plano de slice da Etapa 3 (XHCI + USB HID + storage); preparação técnica subordinada ao master plan
- `architecture/monolith-refactor-roadmap.md`
  - roadmap ativo de divisão dos arquivos C de runtime e teste acima de 900 LOC; rastreia splits feitos e pendentes
- `plans/active/capyos-master-plan.md`
  - plano-mestre ativo e sequencial do CapyOS (autônomo, Etapas 1–17)
- `plans/etapa-16b-execucao.md`
  - ficha de execução sequencial da Etapa 16B (`P00–P20`)
- `plans/STATUS.md`
  - visão executiva da próxima etapa permitida e das etapas bloqueadas
- `plans/historical/implementation-delivered-through-alpha93.md`
  - implementação finalizada até `0.8.0-alpha.93+20260510`
- `plans/README.md`
  - índice dos planos ativos, históricos e experimentais
- `releases/README.md`
  - indice das release notes
- `archive/`
  - material historico, checkpoints antigos e planos descontinuados

## Convencoes

- documentos ativos ficam em pastas por dominio
- nomes de arquivo seguem `lowercase-kebab-case`
- material historico deve ficar em `archive/`
- release notes antigas podem citar identificadores tecnicos antigos ou fluxos
  legados; nesses casos, trate o arquivo como contexto historico, nao como
  instrucoes atuais

## Politica de branches

- `main`
  - branch estavel
  - referencia para release e canal `stable`
- `development`
  - branch de integracao
- branches de feature
  - servem para implementacao e consolidacao tematica antes do merge

Fluxo esperado:

1. feature branch
2. merge em `development`
3. validacao
4. promocao para `main`

## Leitura recomendada

1. `../README.md`
2. `architecture/system-overview.md`
3. `plans/active/capyos-master-plan.md`
4. `plans/STATUS.md`
5. `plans/historical/implementation-delivered-through-alpha93.md`
6. `testing/boot-and-cli-validation.md`
7. `releases/README.md`
