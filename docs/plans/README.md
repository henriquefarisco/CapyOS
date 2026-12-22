# Índice de Planos — CapyOS

> **Status do ecossistema:** todas as entregas (sistema base, desktop, camada visual, aplicativos, navegador, SDK e pacotes) permanecem em **fase alpha (abaixo da `1.0`)**.
>
> **Diretriz arquitetural vigente:** desenvolvimento 100% autônomo, sem acoplamento de runtime com Linux, macOS ou Windows.
>
> A pasta `active/` mantém **um único plano vivo**. A visão executiva consolidada fica em [`STATUS.md`](STATUS.md).

## Estrutura de Pastas

```text
docs/plans/
├── README.md                # este índice
├── STATUS.md                # status centralizado da sequência ativa
├── etapa-16b-execucao.md    # ficha técnica sequencial da Etapa 16B (P00–P20)
├── active/                  # plano-mestre vigente
├── historical/              # planos legados e entregas consolidadas
└── experimental/            # trilhas de laboratório fora da release oficial
```

## Estados Aceitos

- `Ativo`: fonte válida para decisões técnicas atuais.
- `Histórico`: entrega consolidada ou plano arquivado (mantido para rastreabilidade, não orienta implementação nova sozinho).
- `Experimental`: investigação técnica fora de promessa de release.
- `Substituído`: preservado por histórico.

## Documentos Ativos

| Documento | Papel atual |
| --- | --- |
| [`active/capyos-master-plan.md`](active/capyos-master-plan.md) | Fonte de verdade única do roadmap autônomo: Etapas 1–14 concluídas (incluindo instalador paralelo, SMP multicore e containers `capy-container-v1`), Etapa 15 (CapyDisplay alpha / Águas do Brasil), Etapa 16 (`CapyLang` v0.2.0, SDK nativo `0.1.0-alpha`, `CapyBenchmark`), Etapa 16B (navegador genérico `CapyBrowser` `0.8.0-alpha` + carga ELF em disco) e Etapa 17 (estabilização, segurança e preparação futura para `1.0`). |
| [`etapa-16b-execucao.md`](etapa-16b-execucao.md) | Ficha de execução da Etapa 16B com critérios verificáveis `P00–P20`, `T00–T19`, `E01–E09` e `X01–X06`. |
| [`../architecture/decoupled-development-contracts.md`](../architecture/decoupled-development-contracts.md) | Política de fronteira entre o sistema base e os repositórios irmãos. |
| [`../reference/integration/README.md`](../reference/integration/README.md) | Índice dos contratos de integração cross-repo. |

## Entregas Históricas Consolidadas

| Documento | Papel | Consolidado em |
| --- | --- | --- |
| [`historical/implementation-delivered-through-alpha93.md`](historical/implementation-delivered-through-alpha93.md) | Implementação finalizada até `0.8.0-alpha.93+20260510`. | 2026-05-10 |
| [`historical/capyos-master-plan-legacy-through-alpha93.md`](historical/capyos-master-plan-legacy-through-alpha93.md) | Snapshot do plano antes da reorganização sequencial. | 2026-05-10 |
| [`historical/capyos-status-legacy-through-alpha93.md`](historical/capyos-status-legacy-through-alpha93.md) | Snapshot do status antes da limpeza de itens concluídos. | 2026-05-10 |
| [`historical/capyos-master-plan-pre-roi-reorder.md`](historical/capyos-master-plan-pre-roi-reorder.md) | Snapshot das Etapas 3–15 antes da reordenação por impacto ao usuário. | 2026-05-15 |
| [`historical/capyos-master-plan-pre-autonomous-1.0.md`](historical/capyos-master-plan-pre-autonomous-1.0.md) | Snapshot antes do redesenho autônomo (eliminação de acoplamento Linux/macOS/Windows). | 2026-12-10 |
| [`historical/f3-browser-delivered.md`](historical/f3-browser-delivered.md) | F3 browser ring-3 histórico. | 2026-05-03 |
| [`historical/ux-w7-ish-delivered.md`](historical/ux-w7-ish-delivered.md) | UX W7-ish histórica entregue. | 2026-05-03 |
| [`historical/f3-3c-html-viewer-userland-slicing.md`](historical/f3-3c-html-viewer-userland-slicing.md) | Fatiamento histórico parser/render/raster/fetch para ring 3. | 2026-05-03 |
| [`historical/f3-3f-browser-desktop-wiring.md`](historical/f3-3f-browser-desktop-wiring.md) | Integração histórica desktop ↔ engine ring-3. | 2026-05-03 |

## Outros Planos Históricos (`historical/`)

Arquivos mantidos exclusivamente como registro de evolução: `architecture-restructure-and-improvements.md`, `browser-status-roadmap.md`, `capyos-master-improvement-plan.md`, `capyos-robustness-master-plan.md`, `improvement-audit.md`, `m4-finalization-progress.md`, `m5-userland-progress.md`, `mvp-implementation-plan.md`, `platform-hardening-plan.md`, `post-m5-ux-followups.md`, `refactor-plan.md`, `source-organization-roadmap.md`, `system-delivery-roadmap.md`, `system-execution-plan.md`, `system-master-plan.md`, `system-roadmap.md`.

## Planos Experimentais (`experimental/`)

| Documento | Trilha | Observação |
| --- | --- | --- |
| [`experimental/hyperv-network-reset-plan.md`](experimental/hyperv-network-reset-plan.md) | Investigação Hyper-V/rede | Histórico experimental; mantido apenas para consulta. |
| [`experimental/network-hyperv-refactor-and-update-plan.md`](experimental/network-hyperv-refactor-and-update-plan.md) | Refatoração de rede Hyper-V | Histórico experimental; mantido apenas para consulta. |

## Regras de Manutenção

1. `active/` mantém um único plano-mestre vivo.
2. Nenhuma etapa é marcada como concluída sem evidência executada e reproduzível.
3. Ao mover documentos entre pastas, atualize `STATUS.md` e este índice.
4. Validação oficial de release: `VMware + UEFI + E1000` (com smokes QEMU/OVMF independentes).
5. Projetos irmãos entram apenas por contratos versionados em `docs/reference/integration/`.
