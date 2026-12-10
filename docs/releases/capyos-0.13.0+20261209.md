# CapyOS 0.13.0+20261209

A versão `0.13.0+20261209` consolida a próxima entrega coordenada do ecossistema
CapyOS sobre UEFI/GPT `x86_64`, atualizando os módulos `CapyUI 2.28.0` e
`CapyAI 0.3.1` enquanto preserva integralmente as ABIs `capyos-base-v3`,
`capy-ui-widget v2.22`, `capy-ui-desktop-session v1` e `capy-ai-core 0`.

## Destaques desta entrega

- **CapyFS v3 (`CPY3`) e migração `v2 -> v3`:** endereçamento 64-bit, Allocation
  Groups, *extents* em árvore B+ autenticada por árvore Merkle/HMAC-SHA256,
  clonagem Copy-on-Write (`vfs_clonefile` / `reflink`), `fsck_v3` em *streaming*
  com memória limitada e rotina não destrutiva `capyfs_migrate_v2_to_v3`.
- **CapyAI `0.3.1` & CapyUI `2.28.0`:** *selector* `selector-full-v2`,
  planos multi-etapa `TaskPlan v1` confirmados no chat, pré-carregamento e
  worker `pipe_only` sob demanda com entrega verificada, além de responsividade
  reforçada para I/O em lote, downloads e cursor do compositor.
- **Etapa 11B + 11C — ACPI AML, EC, bateria/AC/térmica e tray:** descoberta de
  `DSDT`/`SSDT`/`ECDT`, avaliador AML ACPI 6.6 limitado e somente leitura, EC
  (`PNP0C09`/`ECDT`), provedores `PNP0C0A`/`ACPI0003`/`ThermalZone` e exibição
  real de bateria no system tray do `CapyUI` apenas quando hardware válido está
  presente.
- **Etapa 11D — ACPI S3 Suspend-to-RAM / Resume:** validação de `FACS` e
  vetores `_S3_`, trampolim de retorno `16 -> 32 -> 64` (`s3_wake.S`),
  preservação e restauração de contexto CPU/MSR/FPU/PIC/timer e restauração de
  PCI `BAR5` / portas AHCI pós-despertar (`power-status` e `power-suspend`),
  validada em QEMU/OVMF (`QMP SUSPEND` -> `system_wakeup` -> `WAKEUP` ->
  escrita AHCI pós-S3 e persistência após reboot frio).

## Limites e pendências documentadas

- Os testes automatizados em Linux cobrem build ELF, `release-check`, suíte
  unitária completa, ASan/UBSan e smokes QEMU/OVMF (`no-UART`, `iso-install`,
  `acpi-power`, `acpi-battery`, `acpi-s3`).
- A aceitação em **VMware Workstation + UEFI + E1000** e em hardware físico
  (bateria real, WiFi 802.11 + WPA2/WPA3 e S3 em laptop real) permanece aberta
  para execução em host com VMware/hardware compatível.
- A promoção pública final desta release continua dependendo da assinatura offline
  Ed25519 do operador sobre `release-artifacts.sha256` / `latest.ini`.
- Os builds do sistema consomem `CapyUI v2.28.0` e `CapyAI v0.3.1` via
  `release_siblings.env`; o snapshot imutável assinado `modules-capyos-base-v3-r2`
  preserva os payloads compatíveis `CapyUI 2.27.0` e `CapyAI 0.2.2` até eventual
  assinatura offline de uma revisão `r3` (enquanto os pacotes `v2.28.0` e `v0.3.1`
  seguem publicados diretamente nos repositórios irmãos).
