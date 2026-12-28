# CapyOS — Master Plan sequencial

**Release publicada e âncora de versão (`0.16.0+20261213`, baseline `VERSION.yaml` `0.16.1+20261221`).** As Etapas 1–14 estão entregues e validadas em QEMU/OVMF e VMware Workstation 26.0.1 (`CapyFS v3`, áudio, ACPI/S3 em QEMU, stack WiFi 802.11, `CapyJS` + mídia rica, instalador paralelo, SMP multicore + containers `capy-container-v1` + reserva anti-travamento Core/Desktop). Na branch de integração, as **Etapas 15 (`CapyDisplay 2.0` + `Águas do Brasil` 60 FPS) e 16 (`CapyLang v0.2.0` + SDK Nativo v1 + `CapyBenchmark v0.0.13` + I/O de hardware)** também foram concluídas e validadas. Na Etapa 11, permanecem pendentes exclusivamente validações em hardware físico real (bateria ACPI física, S3 em hardware/DSDT próprio e WiFi RTL8821CE over-the-air). A **Etapa 16B** está aberta para a refatoração do navegador web autônomo 1.0 e remoção dos limites monolíticos em disco/memória, seguida pela **Etapa 16C (Desacoplamento Total, Autonomia Isolada de Repositórios, Limpeza de Legados & Reconciliação Pré-1.0)** como gate bloqueante antes do hardening final e certificação da **Etapa 17**.

**Data de referência:** 2026-12-21
**Versão atual:** `0.16.0+20261213`
**Baseline de compatibilidade:** testar com CPU Intel 4C/8T, UEFI, NVMe e rede
emulada. Os dispositivos físicos de referência são a placa ASUS H510M-E,
a I219-V e a GTX 1660 SUPER. Validar separadamente boot, entrada, persistência
StorVSC e rede NetVSC no Hyper-V. Registrar qual dispositivo cada teste executou.
**Plataforma oficial atual de validação:** `VMware + UEFI + E1000`
**Compatibilidade oficial planejada:** `Hyper-V + UEFI + VMBus/synthetic devices`, promovida na Etapa 17 após certificação completa.
**Público alvo prioritário:** usuário desktop moderno (experiência autônoma, fluida, segura e visualmente refinada inspirada no macOS moderno via `CapyUI`, com isolamento anti-travamento entre núcleo, desktop e aplicativos, e navegador web 100% autônomo e produtivo para uso diário).
**Status:** Etapas 1–16 entregues (Etapa 11 com pendência documentada de hardware físico; Etapas 15–16 validadas na branch de integração); **Etapa 16B (Navegador Autônomo 1.0 & Remoção de Limites Monolíticos)** ativa, seguida pela **Etapa 16C (Desacoplamento Total, Autonomia Isolada de Repositórios, Limpeza de Legados & Reconciliação Pré-1.0)** antes da **Etapa 17 (Hardening 1.0 e Certificação)**.

Este é o único plano ativo. Entregas concluídas foram condensadas e preservadas em
[`../historical/implementation-delivered-through-alpha93.md`](../historical/implementation-delivered-through-alpha93.md).

> **Reorganização em 2026-05-15:** as Etapas 3-15 foram reordenadas por ROI ao usuário desktop comum (preservada em [`../historical/capyos-master-plan-pre-roi-reorder.md`](../historical/capyos-master-plan-pre-roi-reorder.md)).
>
> **Reestruturação de desacoplamento em 2026-05-18:** o plano ativo compromete o sistema base apenas com APIs nativas, sandbox, adaptadores versionados e gates de release, mantendo os projetos apartados em seus próprios repositórios (`docs/architecture/decoupled-development-contracts.md` e `docs/reference/integration/`).
>
> **Reorganização em 2026-12-10 — CapyOS 1.0 100% Autônomo (pré-Etapa 13):** o snapshot anterior foi arquivado em [`../historical/capyos-master-plan-pre-autonomous-1.0.md`](../historical/capyos-master-plan-pre-autonomous-1.0.md). Antes de iniciar a Etapa 13, todo acoplamento com sistemas externos (ABI/kernel/rootfs Linux `CapyLX`, servidor gráfico Wayland, pilha Mesa/lavapipe, ou shims Windows/macOS) foi **totalmente removido do caminho crítico até o CapyOS 1.0**. As **Etapas 13–17** passam a focar exclusivamente em autonomia nativa, performance máxima de hardware, segurança, usabilidade e fluidez: (13) **Instalador & Downloads Paralelos com UI de fila detalhada**, (14) **SMP Multicore + Containers por Aplicação + Reserva Obrigatória Anti-Travamento para Core e Desktop**, (15) **`CapyDisplay 2.0` nativo acelerado por GPU/SIMD como fundação visual moderna para o `CapyUI` estilo macOS**, (16) **`CapyLang`, SDK Nativo v1 e `CapyBenchmark`**, e (17) **Hardening 1.0 e Certificação de Hardware**. Camadas opcionais de tradução em userland (`CapyLX` Linux→CapyOS e `CapyWX` Windows→CapyOS, estilo Wine) ficam explicitamente isoladas no **Horizonte Pós-1.0** (§21), instaláveis apenas se o usuário desejar.

## 1. Regra de execução

A partir desta reorganização, o desenvolvimento segue estritamente sequencial:

1. Uma etapa só pode iniciar quando a etapa anterior estiver 100% concluída (respeitando pendências físicas explicitamente aceitas e documentadas quando aplicável).
2. Cada etapa precisa fechar código, documentação, critérios de aceite e
   validação antes de liberar a próxima.
3. Etapas históricas não voltam ao plano ativo como checklist.
4. **Autonomia absoluta até 1.0:** nenhuma etapa até a versão 1.0 pode depender, embutir ou exigir ABI, servidor gráfico, pilha 3D ou runtime de **Linux, macOS ou Windows** (`CapyLX`/Wayland/Mesa/Win32). Toda camada opcional de tradução para apps externos vive estritamente em **userland pós-1.0** como módulo opcional desacoplado (§21).
5. Segurança, privacidade, performance, responsividade anti-travamento e UX continuam sendo os pilares de aceite.
6. Hyper-V é compatibilidade oficial planejada, mas não substitui a plataforma oficial atual (`VMware + UEFI + E1000`) até fechar seus gates dedicados com evidência externa (Etapa 17).
7. Projetos desacoplados não contam como progresso oficial de etapa até serem integrados por contrato versionado, adaptador CapyOS pequeno e gate externo aprovado.
8. **Invariante Anti-Travamento (a partir da Etapa 14):** nenhuma aplicação de usuário pode esgotar memória ou CPU do núcleo (`Tier 0`) nem da sessão gráfica/controle (`Tier 1`); cada aplicativo executa em seu próprio container com quotas e mecanismo imediato de encerramento forçado pelo usuário.
9. **Autonomia Isolada de Repositórios, Zero Código Legado e Qualidade Estrutural Pré-1.0 (Etapa 16C):** antes da entrega **1.0**, não pode restar código legado ativo, tombstones, stubs incompletos, quarentenas no caminho base ou sujeira estrutural. Cada um dos 8 repositórios deve ser **100% desacoplado e independente**, permitindo que um desenvolvedor clone apenas um repositório isolado e disponha de todo o contexto necessário (`AGENTS.md`, contratos, mocks locais, sanitizadores, testes e empacotamento reproduzível) para evoluir e validar novas features sem depender de outros checkouts — preservando segurança e performance.

## 2. Estado base congelado

A base atual inclui tudo entregue até `0.8.0-alpha.93+20260510`, incluindo:

- fundamentos kernel/userland;
- release tooling e publicação pública;
- rede, DNS, HTTP e hardening de URL/headers;
- update agent com gates locais e remotos;
- fundação GUI/CapyUI;
- `libcapy-tls` metadata-only fail-closed até adaptador BearSSL;
- shims Linux ABI parciais existentes.

Detalhes vivem no documento histórico de implementação finalizada.

## 2.1 Política de projetos desacoplados

O sistema base não deve absorver engines, linguagens, parsers, codecs ou
formatos complexos antes de haver contrato explícito e host tests próprios. A
fronteira oficial é:

- **CapyOS base:** boot, kernel, drivers, storage, rede/TLS, compositor, input,
  timers, sandbox, package install real, APIs nativas e gates de release.
- **Projetos apartados:** CapyLang core, CapyBrowse/HTML core, package format,
  widget model, codecs puros e benchmark harness.
- **Integração:** adaptadores finos, versionados e testados por gates externos
  quando a etapa correspondente estiver ativa.
- **Autonomia Isolada para Desenvolvimento e Validação (obrigatória até 1.0 — Etapa 16C):**
  - qualquer desenvolvedor que clone **um único repositório isolado** deve conseguir compreender arquitetura, contratos e invariantes (via `AGENTS.md` hierárquico + `docs/compatibility.md`/`SECURITY.md`/`README.md` sincronizados), desenvolver novas features, executar `lint`, compilação endurecida (`security`), sanitizadores (ASan/UBSan quando aplicável), testes unitários/contrato/negativos e gerar pacote reproduzível **sem precisar dos repositórios irmãos**;
  - nenhum acoplamento temporário de compilação contra headers internos do kernel (como a exceção interina de `CapyUI` desktop-session) pode sobreviver até a versão `1.0`.

Referências obrigatórias:

- `docs/architecture/decoupled-development-contracts.md`.
- `docs/reference/integration/README.md`.

## 3. Sequência bloqueante de etapas

| Etapa | Tema | Estado | Depende de | Saída para 100% |
|---|---|---|---|---|
| 1 | CapyUI Shell Polish v1 | Concluída | base alpha.93 | desktop familiar Ubuntu/Windows 7-like |
| 2 | Sessão gráfica operacional | Concluída | Etapa 1 | login GUI real e smokes `gui-session`/`mouse-events` |
| 3 | Driver framework + entrada USB HID + storage estável | Concluída (alpha.253) | Etapa 2 | XHCI/USB HID maduro, AHCI/NVMe estáveis, VirtIO opcional, política fail-safe de driver |
| 4 | CapyDisplay 2D + scheduler/multithread runtime | Concluída (alpha.262) | Etapa 3 | camada 2D com damage/double buffer, scheduler cooperativo, multithread runtime e contrato widget/display-list |
| 5 | TLS userland real | Concluída (alpha.264) | Etapa 4 | BearSSL userland com handshake real validado |
| 6 | Apps básicos do desktop maduros | Concluída (alpha.287) | Etapa 5 | apps essenciais, `CapyBrowse Text` para sites de texto/diagnóstico de rede, libcapy-ui inicial e localização PT-BR/ES |
| 7 | Browser usável com web estática moderna | Concluída (alpha.312) | Etapa 6 | HTTPS real, HTML/CSS, imagens, toolbar, histórico, links, cache, limites, sem JavaScript |
| 8 | Release/update gate oficial + instalador polido | Concluída (0.9.2) | Etapa 7 | publicação Ed25519 imutável, ciclo A/B oficial e instalador wizard amigável |
| 9 | Package manager + SDK + ABI estável | Concluída (0.10.0) | Etapa 8 | ecossistema instalável, ABI documentada e integração de package format desacoplado |
| 10 | Áudio + multimídia básica | Concluída e publicada (0.11.3) | Etapa 9 | [Aceite integrado](../../operations/etapa10-acceptance-20261002.md): HDA/AC97/USB, mixer, playlist WAV/OGG e medidores |
| 11 | WiFi + power management + suspend/resume | Validada em VMware/QEMU (`0.13.1`); hardware físico pendente | Etapa 10 | driver WiFi RTL8821CE, WPA2/WPA3, ACPI battery/EC, suspend S3 em QEMU; pendente validação over-the-air e bateria física |
| 12 | JS engine sandboxed + rich web media | Concluída em ambiente VMware/QEMU (`0.15.0`) | Etapa 11 | CapyJS freestanding (`CapyBrowser v0.8.0`) + `CapyCodecs v0.2.0` (GIF/Y4M/MJPEG/AVI) integrados ao runtime `capygfx` e validados em QEMU/VMware |
| 13 | Instalador & Downloads Paralelos + UI de Fila | **Concluída** (`0.16.0`) | Etapa 12 | [Aceite integrado](../../operations/etapa13-installer-parallel-20261211.md) com quatro workers HTTPS por padrão, staging em streaming, retomada e fila por pacote e chunk |
| 14 | SMP Multicore, Containers por App e Reserva Anti-Travamento | **Concluída e validada em QEMU/VMware** (`0.16.0`) | Etapa 13 | [Aceite integrado](../../operations/etapa14-containers-antifreeze-20261213.md): SMP real (LAPIC/IOAPIC/MADT), 4 tiers QoS, reserva obrigatória Core + Desktop, container `capy-container-v1`, Force-Quit em < 5 ms |
| 15 | `CapyDisplay 2.0` Acelerado & Fundação Visual `CapyUI` | **Concluída e validada em QEMU/VMware** | Etapa 14 | [Aceite integrado](../../operations/etapa15-capydisplay2-aguas-do-brasil-20261214.md): `capy-compositor-v2`, `virtio-2d` (`10,11 ms`) & `gop-fb` (`8,68 ms` VMware), blur/sombras/SDF/Noto/CC0 e desktop `Águas do Brasil` em 60 FPS |
| 16 | Ecossistema Nativo (`CapyLang`, SDK v1 & `CapyBenchmark`) | **Concluída e validada (branch de integração)** | Etapa 15 | [Aceite integrado](../../operations/etapa16-native-ecosystem-sdk-perf-20261215.md): `CapyLang v0.2.0` em container Tier 2, `CapyBenchmark v0.0.13`, SDK Nativo v1 (`sdk-capyos-v1`, `SYSCALL_COUNT=55`) e I/O NVMe/AHCI/TCP/TLS/áudio |
| 16B | Navegador Web Autônomo 1.0 & Arquitetura em Disco sem Tetos Monolíticos | **Ativa** | Etapa 16 | Separação estrita OS vs. browser genérico (zero código/UA site-specific, zero bypass de CAPTCHA, oráculo externo Firefox sem dependência Linux/macOS/Windows); entrega ELF em disco (`CapyFS v3` cifrado), remoção dos tetos de 8/16 MiB e `0x04000000`, `capy_mmap` sob demanda e navegador 1.0 completo (HTML5, CSS3, ES6+/TS, streaming A/V, TLS/cookies/CORS/OAuth, edição Office-online, isolamento `capy-container-v1`) |
| 16C | Desacoplamento Total, Autonomia de Repositórios, Limpeza de Legados & Reconciliação Pré-1.0 | Bloqueada | Etapa 16B | Remoção total de legados/tombstones/quarentenas/sujeira; autonomia isolada de dev/validação em 8/8 repositórios (fim do acoplamento `CapyUI`↔kernel, owner único de VM `CapyLang`, alinhamento `CapyBenchmark`/SDK); fechamento de lacunas de segurança/contratos (`first_boot` assinado, streaming sem teto `8 MiB`, VP9/FLAC/Opus/CRC PNG, UA/clipboard, CI SHA-pinned) e reconciliação de docs/versões/performance |
| 17 | Plataforma 1.0 Hardening & Certificação de Hardware | Bloqueada | Etapa 16C | Zero legado/código morto confirmado e 8/8 repositórios autônomos verdes; Secure/Measured Boot, firewall por container, bateria de paridade do navegador 1.0, certificação VMware + Hyper-V + hardware físico Intel, baseline 1.0 |

> **Horizonte Pós-1.0 (§21 — Opcional em Userland):** camadas opcionais de tradução para aplicativos externos (`CapyLX` Linux→CapyOS e `CapyWX` Windows→CapyOS), empacotadas via `capypkg` sobre mecanismo agnóstico em espaço de usuário, sem qualquer dependência no sistema operacional base.


## 4. Etapa 1 — CapyUI Shell Polish v1 (concluída)

**Objetivo:** desktop familiar Ubuntu/Win7-like sem GPU 3D.

**Status:** concluída em `0.8.0-alpha.100+20260510`.

**Owner autoritativo pós-`alpha.241`:** repositório
[`CapyUI`](../../../../CapyUI) via módulo capypkg
`org.capyos.ui.desktop-session` + `org.capyos.ui.widget-core`. O
CapyOS mantém in-tree um fallback de build (`src/gui/desktop/`,
`src/gui/window/`, `src/apps/`) que é compilado quando o sibling
`../CapyUI` não está presente — owner de feature continua o repo
`CapyUI`.

**Resumo dos entregáveis (preservado por contrato):**

- Tema `classic-modern` com tokens de cor, spacing, radius, borda, sombra e estados.
- Taskbar inferior com botão Capy, apps fixados, apps abertos e relógio em pill.
- Launcher com busca textual, categorias visuais, apps recentes/fixados e ações de sessão.
- Decoração de janela com estados ativo/inativo, minimizar, maximizar e fechar.
- Wallpaper padrão e desktop com grid de ícones refinado.
- Toasts/notificações simples alinhadas à paleta ativa.
- System tray NET/SND/SYS/USR.

**Critérios de aceite (fechados):**

- [x] Desktop abre com visual consistente em resolução oficial.
- [x] Launcher abre/fecha por botão Capy e tecla Super.
- [x] Taskbar diferencia app focado, aberto e fixado.
- [x] Janela ativa/inativa tem contraste claro.
- [x] Notificação aparece, expira e não bloqueia input.
- [x] Tudo funciona sem GPU 3D e sem dependência Linux.

Detalhe histórico por alpha (94 → 100) está em
[`../historical/implementation-delivered-through-alpha93.md`](../historical/implementation-delivered-through-alpha93.md)
e em [`../../../VERSION.yaml`](../../../VERSION.yaml).

## 5. Etapa 2 — Sessão gráfica operacional (concluída)

**Objetivo:** transformar a fundação GUI existente em sessão gráfica
completa: login GUI real, dispatcher de input central, frame pacing,
fallback TTY, terminal gráfico, gates externos `gui-session` +
`mouse-events`.

**Status:** concluída em `0.8.0-alpha.237+20260514`; validação externa
final informada como aprovada pelo operador em 2026-05-18.

**Owner autoritativo pós-`alpha.241`:** desktop/window/apps migrados
para [`CapyUI`](../../../../CapyUI) (`org.capyos.ui.desktop-session`).
Auth, criptografia, volume header, runtime de input, dispatcher
central, login window, recovery, session handoff e fallback textual
permanecem no CapyOS core. CapyOS continua dono do compositor,
fontes, surfaces, framebuffer e do `kernel/module_gate.c` que decide
se o desktop é ativado por consulta a
`/var/capypkg/<canonical-name>/installed`.

**Resumo dos entregáveis (preservado por contrato):**

- Runtime gráfico operacional: frame pacing ocioso, tick gráfico
  evita composição/cursor quando cena e cursor estão estáveis,
  taskbar/launcher/desktop icons/File Manager polish, terminal
  gráfico consumindo shell real (prompt/cwd/logout via contrato), fallback `CTRL+ALT+F1` retorna ao TTY nos backends PS/2 e Hyper-V.
- Dispatcher central de input: teclado, scroll, hover/mouse move,
  click, drag, right-click/context menu, todos roteados pelo
  `gui_window_dispatch_event()` com snapshots de saúde e diagnóstico
  determinístico de rotas.
- Login window GUI: view model fail-closed, preview passivo, política
  de credenciais, buffer mascarado com limite e wipe obrigatório,
  redutor puro de input, snapshot de prontidão, evento auditável
  redigido, pipeline completo (UI plan → action plan → event plan →
  route plan → controller plan → presenter plan → binding plan →
  mount/commit/handoff/dispatch/queue/activation/frame/surface/
  compositor/damage/present/schedule/vsync/scanout/display/output/
  blit/framebuffer/flush/barrier/fence/timeline/sync/deadline/
  completion/ack/retire/cleanup/seal/audit/record/receipt/ledger/
  journal/archive/retention/expiry/purge/tombstone/compaction/
  reclaim/release/window plans).
- Login real com submit/autenticação: `userdb_authenticate_with_policy`
  composto com `auth_policy_check_allowed/record_*` (PBKDF2/Argon2id
  constant-time, lockout timing-equalised, dummy salt para
  non-existent users), recovery decision com rotas redigidas
  stay/recovery/resume/text-login, handoff seguro para
  `session_begin`/ativação/shell context/desktop autostart.
- Segurança/auth/storage para sessão persistente:
  header-managed encrypted volumes em produção via novo
  `volume_provider` (`include/security/volume_provider.h` +
  `src/security/volume_provider.c`) — header v1 `CAPYVHDR`
  Argon2id (t=3, m=8192 KiB) com salt CSPRNG per-install,
  HMAC-SHA256 check tag, CRC32 fast bit-rot gate, downgrade
  protection (não cai para legacy quando header está presente).
- Migração transacional legacy → header-managed: planner read-only,
  executor guardado/dry-run, checkpoint persistente auditado, cópia
  reversa segura um bloco por chamada, commit LBA0 por último com
  read-back e abertura final verificada, rollback/abort/cleanup
  operacional, orquestrador automático de passo único.
- Fundação criptográfica CapyOS canônica completa (11 primitivas
  auditadas): SHA-256, SHA-512, HMAC, PBKDF2, HKDF, CSPRNG, AES-XTS,
  ChaCha20-Poly1305 AEAD, X25519 ECDH, Ed25519 signatures, Argon2id
  memory-hard hashing, BLAKE2b, constant-time compare. CSPRNG
  hardening (rdtsc constraint, sha256_clear hygiene, snapshot fresh,
  no leak na stack). Update verifier `ed25519_verify` real (não mais
  esqueleto fail-closed) — `update_agent` operacional pela primeira
  vez. Privacy hardening em `auth_policy_status` (counts agregados;
  zero username leak) e `priv_log_emit` (`actor_role` em vez de
  `actor=<username>`).
- Hardening cross-module printable-ASCII em
  `update_agent_parse.c::parse_buffer_line`, `http_parse_url` (fecha
  CRLF injection) e `http_store_headers` (fecha ANSI escape em
  response headers).
- Smokes reais: gates determinísticos
  `desktop_gui_session_smoke_gate_from_readiness()` e
  `desktop_mouse_events_smoke_gate_from_readiness()`, markers seriais
  públicos `[smoke] gui-session ready` e `[smoke] mouse-events ready`,
  alvos `make smoke-x64-vmware-gui-session` e
  `make smoke-x64-vmware-mouse-events` com DHCP + gui-session +
  mouse-events como gate final.

**Critérios de aceite (fechados):**

- [x] Usuário consegue logar, abrir terminal gráfico e voltar ao TTY.
- [x] Mouse e teclado passam pelo dispatcher sem perda crítica.
- [x] Frame pacing reduz uso de CPU quando o desktop está ocioso.
- [x] Login GUI autentica via PBKDF2/Argon2id constant-time com lockout
      timing-equalised; falha não vaza existência nem timing de conta.
- [x] Volume cifrado boota via header-managed path com Argon2id;
      legacy mounts continuam funcionando; downgrade attack é rejeitado.
- [x] Migração legacy → header-managed tem checkpoint persistente,
      rollback/abort e cleanup verificados.
- [x] Gates externos `gui-session` e `mouse-events` aprovados em
      VMware + UEFI + E1000 com `RELEASE_TAG=0.8.0-alpha.237+20260514`.

**Runbook único do gate externo:**
[`../../operations/etapa-2-external-validation-playbook.md`](../../operations/etapa-2-external-validation-playbook.md).

Detalhe histórico por alpha (101 → 237) está em
[`../../../VERSION.yaml`](../../../VERSION.yaml) (history) e na
[`STATUS.md`](../STATUS.md).

## 6. Etapa 3 — Driver framework + entrada USB HID + storage estável (concluída em alpha.253, 2026-05-21)

**Objetivo:** garantir que o hardware básico de um desktop comum funcione de forma previsível antes de qualquer trilha gráfica avançada ou de apps maduros. Hardware funcionar é pré-requisito de UX.

**Status:** **CONCLUÍDA** em 2026-05-21 com a build `alpha.253`. Slices 3A-3D (XHCI + USB HID) fecharam em `alpha.245` via gate `make smoke-x64-vmware-usb-hid-keyboard`; Slices 3E.1-3E.5 (storage hardening) fecharam em `alpha.251` via scaffolding completo; audit fix em `alpha.252` corrigiu BUG #1 (smoke marker double-emission) e BUG #2 (NVMe CLR queue recreation); sub-slice 3E.4.B em `alpha.253` migrou `dbg_*` → `klog`/`klog_hex` em ahci.c e nvme.c. Gate externo `make smoke-x64-vmware-storage-resilience` validado em VMware + UEFI + E1000 com marker `[smoke] storage-stack ready` observado no COM1 exatamente uma vez. Slices 3F (multi-table AHCI), 3G (fallback policy), 3H (VirtIO-net/block prioritization), 3I (VMware SVGA II) e 3J (USB mass storage), assim como sub-slice 3E.4.C (klog migration nos outros 13 arquivos) e sub-slice 3E.5.B (nvme reset testability), permanecem como follow-ups oportunísticos não-bloqueantes — serão tratados como bug fixes da Etapa 3 quando regressões aparecerem.

**ROI:** alto — teclado USB e storage confiável são base; sem isso o usuário não usa o sistema.

### Entregáveis

- Device manager com enumeração PCI/PCIe, IRQ, MSI/MSI-X, DMA API e logs.
- XHCI enumeration + USB HID class completo (fecha lacuna em `system-overview.md §9`).
- AHCI maduro + NVMe básico estável + tratamento de erros de I/O recuperável.
- VirtIO-net e VirtIO-block como prioridade VM (preserva foco VMware).
- VMware SVGA II como backend secundário para resoluções estáveis.
- Política de fallback: falha de driver não derruba kernel, registra diagnóstico.

### Critérios de aceite (fechados)

- [x] VM oficial sobe com storage/rede/vídeo previsíveis.
- [x] Teclado USB funcional fora do `EFI ConIn` em VMware + UEFI.
- [x] Falha de driver não derruba o kernel sem diagnóstico.
- [x] Driver framework documenta ownership, DMA e teardown.

### Gates externos validados

- `make smoke-x64-vmware-usb-hid-keyboard` — aprovado em alpha.245.
- `make smoke-x64-vmware-storage-resilience` — aprovado em alpha.253.
- `make smoke-x64-iso TOOLCHAIN64=host` continua passando.
- `make all64` + `make release-check` continuam passando.

Evidência externa registrada em `docs/operations/etapa-3-external-validation-playbook.md` (Slice 3D) e `docs/operations/etapa-3-slice-3e-validation-playbook.md` (Slice 3E).

## 7. Etapa 4 — CapyDisplay 2D + scheduler/multithread runtime (concluída em alpha.262)

**Objetivo:** criar uma camada gráfica 2D sólida e introduzir scheduler/multithread cooperativo no runtime — pré-requisito para apps que precisam de paralelismo previsível e UI fluida.

**Status:** **CONCLUÍDA** em `alpha.262+20260602` via **Fase F validada externamente** em VMware + UEFI + E1000 (gate agregado `make smoke-x64-vmware-etapa-4`, 5 markers em ordem). Fases A-E fechadas em código + host tests em alpha.260 (empacotadas em alpha.261); a Fase F externa foi aprovada e a etapa fechada na release alpha.262. Histórico: a **Fase A foi revertida em alpha.255** (alpha.254 rolled back) porque o scaffolding criou ABI paralela em vez de consumir a ABI real do sister `CapyUI`; a correção consome `CapyUI/src/widget/capy_display_list.h` do `CapyUI` `2.22.0` (`capy-ui-widget` v2.22, display-list schema v7 inalterado) via Makefile sibling detection (`CAPYOS_HAVE_CAPYUI_WIDGET`) e adapter CapyOS-side.

**Estado por fase** (fonte única de detalhe: [`etapa-4-closure-tracker.md`](etapa-4-closure-tracker.md)):

- Fase A (adapter) — ✅ código + host tests.
- Fase B (produtor real CapyUI) — 🟡 capability entregue e exercitada por fluxos reais (Terminal, Context menu, Inline prompt no core; Calculator/Text Editor/Settings/File Manager/Task Manager/Taskbar/Notification/Desktop icons via `capy_widget_emit` do sibling). A migração dos demais fluxos de produção é polish **não-bloqueante** — o critério de aceite de capability (render via adapter sem acesso direto ao compositor) já está atendido.
- Fases C (scheduler cooperativo), D (damage tracking + double buffering) e E (thread-crash survives) — ✅ código + host tests, cada uma com seu latch de smoke.

**Fechamento:** a **Fase F** foi **validada externamente** em VMware oficial (`make smoke-x64-vmware-etapa-4`, 5 markers em ordem + regressões da Etapa 3 + `release-check`) e a Etapa 4 foi **fechada na release `alpha.262+20260602`**. A etapa seguinte (**Etapa 5 — TLS userland real**) foi desbloqueada e, em seguida, concluída em `alpha.264`.

**ROI:** médio-alto — UI fluida sem travar é base de qualquer experiência polida; scheduler fecha uma lacuna conhecida em `project-overview.md`.

### Entregáveis

- Abstração de displays, modes, framebuffers, planes e cursor.
- Double buffering, clipping, damage tracking e blits otimizados.
- Cache de glyph/fontes e primitives 2D estáveis.
- API interna para compositor não depender diretamente do framebuffer bruto.
- Contrato CapyUI widget/display-list para permitir que layout de widgets evolua
  desacoplado de compositor, input real e janelas.
- Scheduler cooperativo + multithread runtime (incorporação do gap listado em `project-overview.md`).
- Política de panic/oops controlada quando thread de app falha.

### Critérios de aceite

> Os seis critérios abaixo foram **confirmados externamente na Fase F**
> (VMware + UEFI + E1000, `make smoke-x64-vmware-etapa-4`, 5 markers em
> ordem) e **fechados na release `alpha.262+20260602`**. Rastreabilidade
> critério → fase → evidência → gate em
> [`etapa-4-closure-tracker.md`](etapa-4-closure-tracker.md) §3.

- [x] Compositor redesenha somente regiões danificadas quando possível.
- [x] Cursor e texto não piscam sob resize/move de janela.
- [x] Fallback framebuffer continua funcionando.
- [x] Apps single-threaded existentes continuam funcionais como regressão.
- [x] Thread de app crashando não derruba kernel nem desktop.
- [x] Widget model desacoplado consegue renderizar display list por adaptador
      CapyOS sem acessar compositor diretamente.

### Gates externos recomendados

- `make smoke-x64-vmware-compositor-damage-track` (novo).
- `make smoke-x64-vmware-scheduler-fairness` (novo).

## 8. Etapa 5 — TLS userland real (concluída em alpha.264)

**Objetivo:** avançar `libcapy-tls` de metadata-only para handshake real. Pré-requisito direto para browser HTTPS (Etapa 7) e release/update HTTPS (Etapa 8).

**ROI:** alto — sem HTTPS real, nada moderno funciona (web, update, sync, qualquer serviço).

> **CONCLUÍDA em `alpha.264`** (validada externamente). A `libcapy-tls`
> userland avançou de stub fail-closed para handshake **BearSSL real**
> (`capy_tls_is_supported()==1`): entropia userland (`SYS_GETRANDOM`),
> wall-clock X.509 (`SYS_CLOCK_REALTIME`), trust anchors BearSSL reais,
> ClientHello+SNI, handshake-drive, validação X.509 fail-closed, e o seam
> HTTPS de `capy_net` (`capy_http_get` sobre TLS). A flag
> `CAPYOS_TLS_USERLAND_HANDSHAKE` foi **promovida a default** depois do gate
> externo passar (build flag-on + `make smoke-x64-vmware-tls-handshake`,
> marker `[smoke] tls-handshake ready` no COM1, + `release-check`).
> Auditoria + plano por slice em
> [`../../architecture/etapa-5-tls-userland-readiness.md`](../../architecture/etapa-5-tls-userland-readiness.md).

### Entregáveis

- Adaptador BearSSL inicializa engine somente após todos os gates passarem.
- Trust anchors deixam de ser somente metadata e passam por parse seguro.
- Buffers/contexto BearSSL têm ownership e zeroização explícitos.
- Handshake TLS cliente com SNI, hostname verification e timeout.
- Smoke local `tls-handshake` contra servidor controlado.

### Critérios de aceite

- [x] Erro em qualquer gate mantém fail-closed.
- [x] HTTPS em `libcapy-net` deixa de retornar unsupported para caso válido.
- [x] Certificado inválido falha fechado.

### Gates externos recomendados

- `make smoke-x64-vmware-tls-handshake` (novo).
- `make release-check` continua passando.

## 9. Etapa 6 — Apps básicos do desktop maduros (concluída em alpha.287 — gates externos VMware validados)

**Objetivo:** entregar o primeiro conjunto de apps verdadeiramente usáveis sem CLI, com toolkit estável, ícones oficiais, localização nativa e um navegador textual inicial para validar rede/HTTPS em páginas simples. Esta é a etapa onde o usuário comum começa a perceber valor real.

**ROI:** muito alto — primeiro valor visível ao usuário final.

> **CONCLUÍDA em `alpha.287`** (gates externos VMware validados pelo operador). Etapa grande e
> majoritariamente de repos desacoplados: os apps e o toolkit vivem em
> **CapyUI** (`capy-ui-widget` / `capy-ui-desktop-session`) e o core
> HTML-to-text em **CapyBrowser** (`capy-browser-core`, planejado). O lado
> CapyOS é o conjunto de **adaptadores** (janela, input, FS permitido, tema,
> i18n, lifecycle) + a integração `CapyBrowse Text` pelo contrato
> [`../../reference/integration/browser-core-integration-contract.md`](../../reference/integration/browser-core-integration-contract.md),
> sempre extraindo lógica pura antes de ampliar parser/render acoplado
> (contenção do `html_viewer` histórico). Plano por slice + auditoria de
> estado em
> [`../../architecture/etapa-6-desktop-apps-readiness.md`](../../architecture/etapa-6-desktop-apps-readiness.md).
>
> **Slice 6.1 (concluído) · 6.2–6.5 entregues in-tree (6.4 adapter + app + smoke wiring; pendente só o smoke externo):** readiness audit + plano por
> slice (o documento de readiness acima) — mapeia o estado CapyOS-side **já existente**
> (i18n `localization_select`/`APP_T` em produção desde a F4; apps in-tree
> fallback + CapyUI; tema da Etapa 1) versus os gaps reais: seam
> `CapyBrowse Text` sobre o HTTPS da Etapa 5 **extraindo lógica pura** do
> `html_viewer` legado (contrato `capy-browser-core`); em `alpha.265`,
> `CapyBrowser v0.6.0` publicou o pacote textual `org.capyos.browser.text`,
> removendo o bloqueio de publicação da 6.4; reconciliação do
> **default EN obrigatório** vs. o fallback PT-BR atual de `localization.c`;
> adaptadores de lifecycle/toolkit por contrato CapyUI. O primeiro slice de
> **código** sai do audit; nada de ampliar parser/render acoplado antes de
> extrair a lógica pura.

> **Atualizacao alpha.273 (Slice 6.7 -- idioma de sessao):** novo syscall
> `SYS_GET_SESSION_LANG` (=44, `SYSCALL_COUNT` 44->45) expoe o idioma da sessao
> logada ao ring-3; o `CapyBrowse Text` passou a localizar seus diagnosticos em
> PT-BR/ES (antes fixo em EN), fechando o criterio i18n desta etapa para o caminho
> de erro do navegador. Detalhe por slice em
> [`../../architecture/etapa-6-desktop-apps-readiness.md`](../../architecture/etapa-6-desktop-apps-readiness.md).
>
> **Atualizacao alpha.274 (Slice 6.8 -- erros HTTP claros):** o `CapyBrowse Text`
> passou a exibir um aviso localizado de uma linha para status HTTP de erro (>= 400)
> -- ex. `HTTP 404: Pagina nao encontrada` em PT-BR/EN/ES (fallback EN) --, fechando
> a parte HTTP do criterio "mostra erros claros de DNS/TLS/HTTP". Status < 400
> (sucesso/redirect) nao gera aviso, entao o caminho feliz fica inalterado.
>
> **Atualizacao alpha.275 (Slice 6.9 -- so renderiza conteudo textual):** o
> `CapyBrowse Text` passou a checar o Content-Type da resposta e, para conteudo
> binario (imagem/PDF/octet-stream/...), mostra um aviso localizado PT-BR/EN/ES e
> encerra limpo em vez de passar bytes binarios ao core HTML-to-text (que so geraria
> ruido). text/*, html, xml, json e Content-Type ausente seguem renderizando.
>
> **Atualizacao alpha.278 (Slice 6.6 -- apps-basic-roundtrip, 1o milestone, in-kernel):**
> os apps basicos do CapyUI sao funcoes in-kernel (nao processos ring-3), entao o
> smoke roda cada `<app>_smoke_roundtrip()` headless via o contrato
> `include/apps/apps_smoke.h` (CapyUI 2.22.3) + o orquestrador in-kernel
> `kernel_boot_run_apps_roundtrip` (gated `CAPYOS_APPS_ROUNDTRIP_SMOKE`) que alimenta
> o latch `apps_roundtrip_smoke` (sem `process_exit`) e emite o marker. 1o milestone:
> calculator; expande app-a-app. Gate VMware externo pendente.
>
> **Atualizacao alpha.279 (2o app, + CapyUI 2.22.4):** o conjunto cresce para o
> `task_manager` (`task_manager_smoke_roundtrip` exercita `task_iter`/`process_iter`
> headless); `REQUIRED_APPS=2` e o orquestrador valida `total()==REQUIRED_APPS`
> (recusa rodar em drift -> gate falha, sem falso-positivo).
> file_manager/text_editor/settings seguem.
>
> **Atualizacao alpha.280 (apps-roundtrip COMPLETO, + CapyUI 2.22.5):** o conjunto
> passa a cobrir os 5 apps basicos (+file_manager/text_editor/settings),
> `REQUIRED_APPS=5`. Slice 6.6 completo no nivel de codigo/build; resta o gate
> VMware externo (operador).
>
> **Atualizacao alpha.281 (correcao, + CapyUI 2.22.6):** revisao de correcao
> pegou que `task_manager_smoke_roundtrip` exigia `count_tasks()>=1`, mas a run
> queue pre-login esta vazia (`task_current()==NULL`; o demo que criaria tasks e
> no-op sem `CAPYOS_PREEMPTIVE_DEMO`) -> o gate VMware falharia por timeout em
> runtime. Fix: criterio data-independent (a enumeracao roda + termina estavel).

### Entregáveis

- File Manager, Text Editor, Settings, Image Viewer, Calculator, Log Viewer, Notes/Calendar simples, Media Player de áudio e imagem (sem vídeo ainda — vídeo entra na Etapa 10).
- Adaptadores CapyOS para apps básicos: janela, input, FS permitido, tema, strings localizadas e lifecycle.
- `CapyBrowse Text`: integrar no CapyOS um core HTML-to-text desacoplado, sem JavaScript/CSS avançado, para abrir sites de texto via HTTP/HTTPS, extrair texto/links de HTML simples, fazer word wrap/scroll e servir como diagnóstico amigável de DNS/TCP/TLS/HTTP.
- Contenção do browser/html_viewer histórico: não ampliar parser/render acoplado antes de extrair lógica pura conforme `docs/reference/integration/browser-core-integration-contract.md`.
- Toolkit `libcapy-ui` inicial: button, list, textbox, dialog, menu.
- Ícones oficiais e integração com launcher/taskbar.
- Acessibilidade básica: atalhos de teclado consistentes, contraste mínimo.
- Localização nativa: PT-BR e ES como targets de release; **EN é o fallback base obrigatório** (idioma sempre completo, usado quando uma string PT-BR/ES falta). A **seleção default de idioma segue PT-BR** — invariante "seleção padrão" travado em `test_localization.c`. (Implementado em `localization_select`, Slice 6.5.)

### Critérios de aceite

- [x] Cada app abre, executa função primária e fecha sem crash.
- [x] Falha de um app não derruba desktop.
- [x] `CapyBrowse Text` abre páginas alvo de texto/HTML simples, mostra erros claros de DNS/TLS/HTTP e não executa JavaScript.
- [x] HTML-to-text e widget layout entram por contratos versionados, com adaptador
      CapyOS pequeno e testável.
- [x] Apps usam o tema da Etapa 1.
- [x] Strings de UI dos apps estão localizadas em PT-BR e ES com fallback EN.

### Gates externos validados

- `make smoke-x64-vmware-apps-basic-roundtrip`: VALIDADO em VMware + UEFI + E1000 (operador).
- `make smoke-x64-vmware-capybrowse-text`: VALIDADO em VMware + UEFI + E1000 (operador).

Etapa 6 fechada em `alpha.287`. Nota: o caminho de instalação de módulos remotos
(que entrega a desktop session do CapyUI) estava quebrado por um bug de byte-order
no `connect` do kernel, corrigido e validado em runtime em `alpha.286`; o
`alpha.287` adiciona o gate de CI de download real de módulos + a guarda
anti-drift do pin, fechando a lacuna que deixou o bug escapar.

## 10. Etapa 7 — Browser usável com web estática moderna

**Fechada em `alpha.312`:** o runtime gráfico estático navega sites reais com
toolbar, endereço, voltar/avançar/reload, redirects, HTML/CSS, imagens, links,
scroll, cache e erros limitados. O smoke QEMU controlado prova redirect + CSS +
imagem + clique + histórico + reload. JavaScript permanece reservado à Etapa
12; formulários avançados e streaming incremental são melhorias posteriores,
não bloqueadores do browser estático solicitado.

**Objetivo:** evoluir o `CapyBrowse Text`/`html_viewer` para browser gráfico usável em sites HTTPS estáticos modernos. JavaScript fica fora desta etapa (entra na Etapa 12); o foco é HTTPS, decode robusto, streaming render, cache e formulários.

**ROI:** muito alto — abre acesso à internet real para o usuário.

> **Histórico da abertura em `alpha.288`** (Etapa 6 fechada em alpha.287): esta
> etapa foi concluída em `alpha.312`. O core estático já estava host-testado em
> **CapyBrowser** (`capy-browser-core` v0.6.5: DOM M1, CSS M2,
> block layout M3a, display-list versionado `capy_dl` M3b) e os decoders em
> **CapyCodecs** (`capy-codec-image` v2). O lado CapyOS é o **render backend**
> (consumir o display-list desacoplado), a superfície gráfica ring-3, o decode
> inline, cache/cookies e o wiring do app — compositor e input permanecem no
> CapyOS base; o parser/layout/display-list permanecem substituíveis (critério 6).

### Plano de slices (sequencial, fatias verticais testadas)

- **7.1 — render backend do display-list (CONCLUÍDO em `alpha.288`):** consumidor CapyOS-side `userland/bin/capybrowse/browser_render.{c,h}` (`capyos_browser_render_text`) que rasteriza o `capy_dl` desacoplado num grid de caracteres (modo texto; fiel porque a geometria já é em células), determinístico, fail-closed, com sanitização de conteúdo remoto não-confiável; host-testado. Primeiro backend substituível do display-list (critério 6).
- **7.2 — superfície gráfica ring-3 + raster em pixels (núcleo CONCLUÍDO em `alpha.289`):** ABI de 6 syscalls ring-3 (`SYS_WINDOW_CREATE`/`SURFACE_FILL`/`SURFACE_BLIT`/`WINDOW_POLL_EVENT`/`WINDOW_PRESENT`/`WINDOW_DESTROY`) com **isolamento Opção A** — o app compõe pixels no próprio buffer e faz copy-in validado (bounds/overflow/ownership fail-closed); nunca recebe ponteiro de surface do kernel, referenciando a janela só por um handle opaco rastreado por pid (limpeza automática no exit/reap). Módulo `kernel/syscall_gfx.c` (handlers) com vtable injetável `struct syscall_gfx_ops` + backend de compositor `kernel/syscall_gfx_init.c`; rasterizador CapyOS `userland/bin/capybrowse/browser_render_pixel.{c,h}` que pinta o **mesmo** `capy_dl` em ARGB32 (RECT/TEXT com font 8x8 compartilhada/IMAGE placeholder/LINK underline + parser de cor CSS). Host-testado (handlers via fake backend: ownership, bounds, fail-closed, copy de pixels; rasterizador com assertivas de pixel) + `make all64` linka o backend do compositor. Segundo backend substituível do `capy_dl` (critério 6), agora em pixels.
  - **7.2.2 — boot smoke ring-3 (CONCLUÍDO em `alpha.290`):** app gated `/bin/capygfx` que cria uma janela, preenche, compõe pixels no próprio buffer e os blita, apresenta e faz poll — exercitando os 6 syscalls contra o compositor **real** num boot dedicado (`kernel_main` inicializa o compositor sobre o framebuffer de boot + `syscall_gfx_install_default_ops` sob o gate `CAPYOS_GFX_SMOKE`; saída 0 ⇒ `process_exit` emite o marker COM1 `[smoke] capygfx ready` e o observer de teardown destrói a janela). Validado em **QEMU** (`make smoke-x64-qemu-capygfx` — marker observado, smoke passou). Gate VMware oficial `make smoke-x64-vmware-browser-graphical` mapeado (mesma imagem) e **pulado** neste ciclo (sustentado por QEMU); ao reabilitar a validação VMware, confirma também o render visual ao vivo quando a integração com o desktop interativo (CapyUI) ligar o loop do compositor.
- **7.3 — pipeline real HTML→display-list (núcleo host-provado em `alpha.291`):** adapter CapyOS-side `userland/bin/capybrowse/browser_pipeline.{c,h}` (`capyos_browser_build_display_list`) que dirige os cinco estágios puros do core desacoplado do CapyBrowser — `capy_html_parse` → `capy_css_parse` → `capy_css_cascade` → `capy_layout` → `capy_displaylist` — produzindo o `capy_dl` a partir de HTML(+CSS); arenas em `.bss` (~1 MiB), single-shot, determinístico, fail-closed. **Movido à frente do decode de imagem** porque é o pré-requisito: os nós do display-list (inclusive IMAGE) vêm do pipeline. Provado em host por um binário de teste focado (`make test-browser-pipeline`, sem `capylibc-net` para evitar a colisão de símbolo `capy_url_parse`): HTML→display-list (texto + resolução de link relativo→absoluto) **e** HTML→pixels (rasteriza o display-list real via o backend da 7.2). O boot smoke ring-3 do pipeline foi **CONCLUÍDO em `alpha.292`**: o app gated `/bin/capygfx`, quando o core gráfico está presente, renderiza uma página HTML embutida **via o pipeline** → rasteriza → blita pela ABI da 7.2 → present, provando **HTML→pixels→janela em ring-3** contra o compositor real (validado em QEMU — marker `[smoke] capygfx ready`; confirma também que ~1.33 MiB de `.bss` carregam e que o pipeline inteiro executa em ring-3 sem falha; o binário linka os 11 TUs do core **sem** `capylibc-net`, evitando a colisão de `capy_url_parse`). A orquestração com fetch real (HTTPS) + modo texto como fallback (critério 5) e a janela interativa no desktop (CapyUI) seguem depois.
- **7.4 — decode de imagem inline (núcleo host-provado em `alpha.293`):** primeiro, **pré-requisito cross-repo** — `CapyBrowser 0.6.6` faz o nó IMAGE do display-list carregar o `src` resolvido (em `url_off`/`url_len`, os mesmos campos do LINK; aditivo, `CAPY_DL_VERSION` inalterado), pois o rasterizador só tem o display-list para descobrir a imagem. Depois, lado CapyOS: adapter `userland/bin/capybrowse/browser_image.{c,h}` para `capy-codec-image` v2 (injeta um bump allocator de arena `.bss` 512 KiB + inflater zlib `tinf` in-tree; fail-closed; o CapyOS nunca decoda por conta própria), e o rasterizador `browser_render_pixel.{c,h}` ganha um callback `resolve_image` + blit escalado — um nó IMAGE com `src` resolvido e pixels decodificados é blitado escalado à caixa do nó (`images_decoded`), com o placeholder bordado + label `alt` como fallback. Provado em host por `make test-browser-pipeline` (`19/19`: decode BMP→ARGB, PNG 2×2 via tinf→RGBW, bytes inválidos→fail-closed, rasteriza-com-imagem) + `make test`/`layout-audit`/`make all64` (clean) verdes; kernel byte-idêntico. A **prova de decode em ring-3** foi **CONCLUÍDA na sub-fatia 7.4.2 (`alpha.294`)**: o `capygfx`, quando o core de codecs também está presente, embute um `<img>` numa página, decoda um PNG 2×2 real **em ring-3** (CapyCodecs `capy-codec-image` v2 + `tinf`) e o blita no nó IMAGE do display-list (em vez do placeholder); `make smoke-x64-qemu-capygfx` passou em QEMU+OVMF (marker `[smoke] capygfx ready` gatado por `images_decoded>=1`, ~1.83 MiB de `.bss` mapeados/zerados em ring-3 pelo ELF loader). Fecha o decode de imagem inline da Etapa 7. (Era 7.3; reordenado para depois do pipeline, que é quem emite os nós IMAGE.)
- **7.5 — HTTP cache, cookies por domínio, formulários simples (núcleo do cache host-provado em `alpha.295`):** primeiro componente — cache de respostas HTTP limitado (subconjunto do RFC 7234) CapyOS-side `src/net/services/http/http_cache.{c,h}` (irmão do `dns_cache`; cache/cookies são adapters do CapyOS, não do core desacoplado do CapyBrowser). Puro, determinístico, fail-closed, com **relógio injetado** e **store fornecido pelo chamador**; só GET; status cacheável; honra `Cache-Control: no-store`/`no-cache`; não cacheia respostas com `Vary`; frescor por `max-age`/`Expires`-`Date`; idade por RFC 7234 §4.2.3; validadores `ETag`/`Last-Modified` → revalidação condicional (`If-None-Match`/`If-Modified-Since`) + refresh em `304`; store LRU limitado; + parser IMF-fixdate. Host-provado por `run_http_cache_tests` (~30 checagens em 10 grupos) + `make all64` linka o módulo (dead code até o fetch path ligar). **`alpha.296`** acrescentou a camada de orquestração `http_cache_fetch` (fluxo RFC 7234 com transporte **injetado** por ponteiro de função: FRESH serve sem fetch, STALE revalida com condicionais + 304/200, MISS busca+armazena) + o armazenamento fiel de headers/`Location`, host-provado por `test_fetch_orchestration` (incl. a **2ª-visita-servida-do-cache-sem-refetch**). Os **cookies por domínio** foram **host-provados em `alpha.297`** — jar RFC 6265 subset `src/net/services/http/http_cookies.{c,h}` (parse Set-Cookie + Domain/Path/Max-Age/Expires/Secure/HttpOnly; rejeição cross-domain anti-injeção §5.3; default-path §5.1.4; delete por expiry; envio domain+path-match + Secure→https ordenado por path mais longo §5.4; evicção), mesmo padrão puro/relógio-injetado/jar-do-chamador do cache, provado por `run_http_cookies_tests` (~40 checagens). **`alpha.298`** compôs cache+cookies num `http_session` (`src/net/services/http/http_session.{c,h}`: anexa o header `Cookie` da request, roda o fluxo de cache, colhe `Set-Cookie` da resposta de rede), host-provado por `run_http_session_tests`. Com isso a **camada PURA de fetch-policy da 7.5 está completa** — cache, cookies, a sessão que os compõe, e os formulários (já prontos no core do CapyBrowser, `capy_form_submit`). Resta apenas o **binding de transporte real**: estender o `capy_http_get` do capylibc-net para aceitar headers de request (Cookie + If-None-Match) + um runtime de navegador multi-fetch/persistente que se beneficie do cache (o app de texto single-shot não), com um smoke QEMU de 2ª-visita-servida-do-cache — depois a 7.6 (streaming / limites de memória-tempo por página / endurecimento de certificado+mixed-content). **alpha.301:** binding de transporte ENTREGUE (capy_http_get_with_headers no capylibc-net, aditivo) + runtime multi-fetch persistente `browser_fetch` (http_session vivo sobre o transporte real): 2a-visita-servida-do-cache + cookies same-site host-provados (`tests/net/test_browser_fetch.c`), + prova de link ring-3 `capymultifetch-elf` (pilha inteira freestanding CC64). Falta o smoke de RUNTIME (boot hook + servidor cacheavel controlado + smoke-x64-{qemu,vmware}-browser-multifetch). **alpha.302:** smoke de RUNTIME do browser-multifetch PASSOU em QEMU real (smoke-marker-pattern completo: latch host-testado + boot hook + blob + smoke-x64-{qemu,vmware}-browser-multifetch) -- prova de que a 2a visita e servida do cache sem 2a chamada de rede, validada por kernel E servidor host independentemente. Gate VMware oficial definido, pendente do operador. **alpha.303:** desbloqueio arquitetural (capygfx agora linka capylibc-net via rename de capy_url_parse no core grafico, isolado de HOST_CFLAGS/browser_pipeline_tests) + fetch de imagem pela rede no navegador grafico via gate de mixed-content -- PROVADO EM QEMU (smoke-x64-qemu-capygfx-net-image) sem regressao no smoke alpha.294 (re-executado, continua passando) nem no build de producao (capyos64.bin byte-identico). Gates VMware oficiais definidos, pendentes do operador. **alpha.304 (Slice B, parcial):** primeiros passos p/ lancar capygfx como app real numa sessao de desktop JA RODANDO (nao mais so boot-exclusivo) -- kernel_spawn_capygfx_desktop (spawn nao-noreturn) + backend syscall_gfx instalavel sob demanda + blob fora do gate de smoke + comando de shell open-browser-graphical. PROVADO EM QEMU que o spawn e escalonado corretamente (espelha kernel_boot_run_two_busy_users). RESTAM (investigacao dedicada mapeou 5 subsistemas): integracao com o loop REAL desktop_runtime_start do CapyUI (esta prova usa um supervisor sintetico) e a ponte de eventos de mouse/teclado (achado critico: a fila do syscall_gfx so recebe eventos de ciclo de vida de janela hoje) -- a segunda exige mudancas no repo irmao CapyUI. Gates VMware oficiais definidos, pendentes do operador. **alpha.305 (Slice B, item 4):** ponte de eventos de input mouse/teclado para janelas ring-3 -- struct gui_window ganha gfx_owner_pid (aditivo); gfx_owned_redirect() no dispatcher do CapyUI re-empurra input na fila para janelas ring-3. Host-testado + regressao QEMU confirmada (ambos smokes do capygfx continuam passando). RESTAM: integracao com o loop real desktop_runtime_start (sem smoke fim-a-fim login+clique ainda) e a governanca cross-repo (bump de versao CapyUI + matriz de compatibilidade), deliberadamente deixados pendentes para o operador. **alpha.306:** correcao de corrida do `kernel_spawn_capygfx_desktop` (secao critica `process_create`→`scheduler_add` sob `cli()/sti()`), achada por travamento real em VMware ao rodar `open-browser-graphical` numa sessao logada. **alpha.307 (correcao do segundo travamento):** o freeze de `help`/`help-any` no shell grafico "com pacotes instalados" (registrado como problema separado nao investigado no alpha.306) foi **root-caused e corrigido** — `shell_paginate_content` (`src/shell/core/shell_main/output_files.c`) escrevia direto no framebuffer de boot via `vga_putc`/`vga_newline` (por tras do compositor → tela solida/"azul") e bloqueava em `tty_getc()` no prompt "-- mais --"; numa sessao grafica o teclado chega pelo dispatcher da GUI, nao pela fila do `tty_getc`, entao a leitura nunca retornava → congelamento. So disparava "com pacotes instalados" porque os comandos extras de app de desktop empurram a listagem do `help-any` acima do limiar do pager (20 linhas). Fix: quando um sink de saida redirecionado esta instalado (`g_shell_output_write != NULL`, o terminal grafico do CapyUI), a paginacao roteia o conteudo inteiro pelo sink (`shell_print`) e pula o pager bloqueante — o widget de terminal tem seu proprio scrollback. Protege tambem os outros chamadores do pager (`update_status`, `recovery_overview`). Validado por `make test` verde + `make all64 PROFILE=full CAPYOS_DESKTOP_GRAPHICAL_BROWSER=1` limpo; reteste VMware pelo operador recomendado. **alpha.308 (+ CapyUI 2.22.7/2.23.0):** fecha os 3 problemas de campo do desktop + 2 features do launcher. (1) `open-browser-graphical` nao abria janela: root cause no BUILD — a variavel `CAPYOS_DESKTOP_GRAPHICAL_BROWSER=1` so linkava o blob; o define C nunca chegava aos TUs do kernel (so smoke targets passavam `EXTRA_CFLAGS64`), entao o comando respondia "not built into this kernel"; alem disso o loop interativo (`CAPYGFX_DESKTOP_INTERACTIVE`) era opt-in, e sem ele o capygfx sai imediatamente (janela destruida no ato). Fix: navegador grafico vira **padrao no perfil full** (variavel → `CFLAGS64 += -D...` + blob) e o loop interativo vira padrao no blob de producao (excluido nos smokes boot-exclusivos, que dependem do exit-0). (2) `exit` no terminal grafico derrubava o desktop inteiro (`desktop_stop()`); agora fecha so a janela do terminal via `compositor_destroy_window` (logout continua explicito: menu Sair / `bye`). (3) `help-any` sem scroll: os dois painters do terminal (raw `terminal_paint` e o renderer display-list) ignoravam `scroll_offset`; novo acessor `terminal_view_cell` compoe a view scrollback+live nos dois, `TERM_SCROLLBACK` 64→128, roda do mouse ja roteada + PgUp/PgDn/setas no `desktop_terminal_key`, digitar volta ao vivo. Launcher (CapyUI 2.23.0): registro unico `desktop_menu_apps` alimenta o menu; entrada **"Navegador"** (hook estavel `kernel_desktop_open_browser_graphical`, falha nunca silenciosa) e toggle **"Lista completa"** (catalogo inteiro em ordem alfabetica na categoria Apps; apps de modulo tem atalho pronto — disponibilidade sondada no clique). **alpha.309 (+ CapyUI 2.23.1) — fix do travamento de campo do reteste VMware ("tela toda azul" ao abrir o navegador numa sessao viva):** o tick preemptivo (policy PRIORITY, APIC 100Hz) podia preemptar o desktop NO MEIO de `compositor_render` (o capygfx entao mutava janela/surface/damage por syscall) e o reaper de zumbis do tick podia destruir janelas em contexto de IRQ no meio do frame — mesma familia do alpha.306, agora no compositor; nenhum smoke combina desktop real + capygfx + tick preemptivo (lacuna registrada desde alpha.304). Fix: **preempt guard** contado no scheduler (`scheduler_preempt_disable/enable` — tick mantem contabilidade/wake mas adia reaping e preempcao) + o loop do desktop envolve cada frame no guard, tornando o frame unidade atomica e `task_yield`/frame delay o unico ponto onde o capygfx roda (entre frames, compositor quiescente). Teste host `test_preempt_guard_defers_reap_and_switch`. Nota operacional: a VM VMware do operador estava **sem porta serial** — configurar COM1→arquivo (playbook Etapa 2) para futuros diagnosticos.
- **7.6 — streaming render, limites de memória/tempo por página, endurecimento da política de certificado/mixed-content (política de fetch host-provada em `alpha.299`):** primeiro componente do endurecimento — `src/net/services/http/http_fetch_policy.{c,h}` (CapyOS-side): allow-list de scheme + navegação **HTTPS-first** (http→UPGRADE) + bloqueio de **mixed-content** (uma página https recusa sub-recurso http/file/javascript; nega por padrão), puro/determinístico/fail-closed/sem-estado, host-provado por `run_http_fetch_policy_tests`. É o gate que a busca de sub-recurso de rede (ex.: as imagens da 7.4 quando vierem da rede) e a navegação top-level aplicam antes de conectar. **`alpha.300`** acrescentou o store **HSTS** (`http_hsts.{c,h}`, RFC 6797: um `Strict-Transport-Security` recebido sobre conexão segura torna https **obrigatório** para o host/subdomínios até expirar; derrota SSL-stripping), que compõe com a política de fetch (HSTS torna o UPGRADE obrigatório). Restam: tracker de orçamento de memória/tempo por página, endurecimento adicional da política de certificado, e o streaming render — mais o binding de transporte que liga toda a suíte de políticas de fetch (cache/cookies/sessão/segurança/HSTS) ao runtime de um navegador multi-fetch. **alpha.301:** a politica de fetch + o HSTS agora estao VIVOS no runtime (`browser_fetch_plan`: HTTPS-first + HSTS obrigatorio com colheita de Strict-Transport-Security; `browser_fetch_subresource_allowed`: gate de mixed-content -- imagem http em pagina https bloqueada) + `page_budget` (limites de memoria/tempo por pagina, fail-closed) host-provados. Falta: streaming render progressivo na UI + endurecimento adicional de certificado + os gates de aceite VMware.
- **7.7 — navegador gráfico como app real numa sessão de desktop viva (alpha.302–309 + trabalho in-tree pós-309):** a Etapa evoluiu do boot-smoke isolado para o `capygfx` coexistindo com o `desktop_runtime_start` real do CapyUI. Entregue e (majoritariamente) provado em QEMU: **alpha.302–303** resolvem a colisão de símbolo `capy_url_parse` (rename cirúrgico) e ligam o fetch de sub-recurso (imagem) por rede através do gate de mixed-content; **alpha.304** cria o spawn não-noreturn `kernel_spawn_capygfx_desktop` (`process_create`+`elf_load_into_process`+arma primeiro dispatch+`scheduler_add`, sem `process_enter_user_mode`), instala o backend de produção do `syscall_gfx` sob demanda e embute o `capygfx` fora do gate de smoke; **alpha.305** entrega a ponte de input (`gfx_owner_pid` na `struct gui_window` + `gfx_owned_redirect` no dispatcher do CapyUI) que re-empurra mouse/teclado/scroll de janelas ring-3 na fila `gui_event`; **alpha.306** torna o trecho crítico do spawn atômico via `cli()/sti()` (mesma garantia dos chamadores de boot, agora fora do boot); **alpha.307** corrige o pager bloqueante do shell gráfico; **alpha.308** promove o navegador gráfico e o loop interativo a padrão no perfil full, faz o `exit` do terminal fechar só a janela e liga o scroll do scrollback; **alpha.309** adiciona o preempt guard do scheduler (`scheduler_preempt_disable/enable`) que torna cada frame do desktop uma unidade atômica de escalonamento (fix da tela azul do VMware).
  - **Trabalho in-tree pós-alpha.309 (rotulado `alpha.310`/`alpha.311` no código; bump de `VERSION.yaml` + gate VMware ainda PENDENTES):** (a) **NXE consistente em todas as CPUs** — BSP (`entry64.S`) e APs (`ap_boot.S`) passam a habilitar `EFER.NXE`; o `capygfx` é o primeiro binário com `.rodata` NX separado e a firmware UEFI da VMware inicia com NXE off → `#PF` de bit reservado sem esse fix (QEMU/OVMF mascarava por iniciar com NXE on); (b) **kernel constrói e possui suas próprias page tables** (identidade 0–16 GiB com páginas huge de 2 MiB, preservando a metade alta do firmware) em vez de herdar as tabelas voláteis do firmware; (c) **usabilidade do navegador**: corrige o poll (`gui_event_poll` retorna `0`/`-1`, nunca `1` — o backend checava `!= 1` e nunca entregava evento nenhum), adiciona **window-gone → CLOSE** (fechamento robusto independente do CLOSE enfileirado), faz `task_sleep` **degradar para yield** quando não há como acordar (host sem tick de APIC — capygfx dormia para sempre e nunca via o CLOSE), e adiciona scroll ao rasterizador (`capyos_browser_render_pixels_scrolled`, `(0,0)` == render original); (d) **engenharia reversa completa da integração browser↔sistema + testes unitários** (esta sessão): novo `tests/kernel/test_task_sleep.c` (predicado `scheduler_can_sleep_current` incl. o caso `total_ticks==0` da VMware + os dois ramos de `task_sleep`), novo `tests/gui/test_syscall_gfx_backend.c` (1ª cobertura host do backend real `syscall_gfx_init.c`: o fix `!= 0`, window-gone→CLOSE repetível, tradução de eventos, filtro de `window_id`), + extensões em `test_syscall_gfx.c` (ownership de poll/blit, overflow de 16 Mpx, sanitização de título) e `test_browser_render_pixel.c` (scroll ↑/←, `(0,0)`==unscrolled, off-screen→bg, fail-closed com offset). `make test` + `make layout-audit` verdes.

### Débitos técnicos e hardening da Etapa 7 (auditoria pós-alpha.309)

Os itens 1, 2, 5 e 7 abaixo foram fechados em `alpha.312` com fila/poll por
janela, guarda de instância/foco, ownership de page tables e teardown/reap de
processos. Os itens restantes são melhorias não bloqueantes do escopo estático.

> Estes itens NÃO bloqueiam o mecanismo já provado (spawn/scheduler/input/close/scroll), mas devem ser fechados antes de declarar o navegador gráfico "usável em campo" e antes do gate `smoke-x64-vmware-browser-https-static`.

1. **[Etapa 7 — antes do gate VMware] Fila de eventos single-consumer (correção nº 1).** `gfx_backend_poll_event` (`src/kernel/syscall_gfx_init.c`) é o único consumidor da fila `gui_event` compartilhada e **retira-e-descarta** qualquer evento de outra janela, além de consumir silenciosamente FOCUS/BLUR/PAINT/TIMER. Latente hoje (uma janela gfx), mas quebra com **2+ janelas ring-3** (uma rouba o input/close da outra) e faz o loop de drain do `capygfx` **parar cedo** (retorno `0` é ambíguo: "vazio" vs. "descartei um alheio"). Fix: fila por janela/handle ou filtrar-no-lugar sem desenfileirar o alheio.
2. **[Etapa 7] Sem guarda de instância única do `capygfx`.** Cada "abrir navegador" cria um processo ring-3 novo (~50 frames de page-table por spawn). Com o teto de 64 tasks, abrir/fechar em sequência pressiona a tabela de tasks e a PMM. Apps in-kernel já fazem "focar se já aberto"; o navegador ring-3 precisa do mesmo guard.
3. **[Etapa 7] `task_sleep` degradado vira busy-spin ~100% CPU** em host sem tick, e há risco de **trava** se o APIC ticar e depois parar (o guard só checa `total_ticks==0`; um `wake_tick` já agendado nunca seria alcançado). Endurecer o guard (ex.: detectar "tick parou há N") e considerar reduzir o spin.
4. **[Etapa 7] Fail-safe morto.** `CAPYGFX_DESKTOP_POLL_MAX_ITERS` está definido em `userland/bin/capygfx/main.c` mas **nunca é referenciado** no loop interativo — o loop não tem teto de iterações (mitigado pelo window-gone→CLOSE, mas o fail-safe documentado não existe). Reativar ou remover o define.
5. **[Etapa 7/8] Frames de page-table do firmware não são reservados explicitamente na PMM.** Após o kernel assumir as próprias tabelas, os frames de tabela do firmware ficam protegidos só incidentalmente (não-tipo-7 conventional + scan de read-only). Adicionar reserva explícita (ou um assert `pmm_alloc_page() != CR3-do-firmware`) em `vmm_build_kernel_tables` — é a fronteira delicada por trás de toda a saga de travas VMware.
6. **[Etapa 7] Ponte de input só existe no dispatcher do CapyUI** (`gfx_owned_redirect`), não no fallback in-tree `src/gui/window/window_dispatcher.c` — um build sem o sibling perde silenciosamente o input do navegador. Documentar como limitação conhecida ou portar o choke point.
7. **[Etapa 7] Reaping depende do `capygfx` ser órfão** (desktop não roda numa thread de processo). Um `capygfx` parented viraria um zumbi que vaza slot de processo + address space (sem init/PID 1, sem `wait()`). Garantir/documentar a invariante do órfão ou dar um dono que colha.
8. **[transversal] Sem cobertura host do caminho de spawn/clone-de-AS/build-de-tabelas/`elf_load`** — é smoke-only por natureza (precisa de MMU real). Manter o smoke de respawn (`CAPYOS_ELFLOAD_RESPAWN_SMOKE`, contagem de `free_pages` monotônica) como detector de vazamento e observar o `gfxspawn_diag` no COM1 no protocolo de abrir/fechar N vezes.

> **Sinal de campo restante:** o "freeze cumulativo do host VMware após muitos ciclos abrir/fechar" (sem panic do guest) é consistente com a combinação dos débitos 2 + 3 (+ possivelmente 5) — não é pego por teste unitário. Protocolo de reteste: abrir/fechar o navegador algumas vezes observando o `gfxspawn_diag` no COM1; `free_pages` não-monotônico = vazamento (então priorizar o débito nº 2).

### Entregáveis

- HTTPS funcional via TLS Etapa 5 e política de certificados do sistema base.
- Migração incremental a partir do `CapyBrowse Text`, preservando modo texto como fallback/diagnóstico de rede.
- Integração de core HTML/CSS/display-list desacoplado; compositor e input continuam no CapyOS base.
- Streaming render para páginas grandes (fecha gap `feature/browser-internet-improvements` em `system-overview.md §10`).
- Image decode JPEG/PNG/WebP em produção via contrato de codecs puros e backend CapyOS de render.
- HTTP cache em memória + persistência simples em disco sob política do sistema base.
- Cookies básicos com escopo por domínio sob storage/sandbox do sistema base.
- Formulários simples (login, busca).
- Limites de memória/tempo por página, mensagens de erro úteis e bloqueio explícito de scripts nesta fase.

### Critérios de aceite

- [x] Páginas alvo (wikipedia, blog estático, docs, search engine simples, news estático) carregam e renderizam sem travar a UI.
- [x] HTTPS válido carrega; HTTPS inválido falha fechado com mensagem clara.
- [x] Imagens JPEG/PNG aparecem inline.
- [x] Cache acelera segunda visita observavelmente.
- [x] Modo texto continua disponível quando render gráfico, imagem ou CSS falha.
- [x] Parser/layout/display-list permanecem substituíveis sem acoplar core puro ao compositor.

### Gates externos recomendados

- `make smoke-x64-vmware-browser-https-static` (novo) com lista alvo de 5 sites.
- `make smoke-x64-vmware-browser-text-fallback` (novo).

## 11. Etapa 8 — Release/update gate oficial + instalador polido (concluída na 0.9.2)

**Objetivo:** fechar a release operacional com CI/smoke oficial, update HTTPS
real e wizard de instalação amigável. Objetivo concluído na `0.9.2`: os
materiais Ed25519 foram publicados numa release imutável e o ciclo
apply/reboot/rollback/reapply/health passou no VMware oficial.

**ROI:** médio-alto — confiança e manutenção contínua para o usuário final.

### Entregáveis

- Fingerprint real da chave offline que assina checksums versionado em
  `.github/release-policy/release-checksum-ed25519.sha256`; a chave distinta do
  update-agent continua pinada no runtime.
- CI executa smoke VMware+E1000 com DHCP/DNS/HTTP/HTTPS.
- `update-fetch` e payload HTTPS passam em ambiente controlado.
- Release gate valida o draft autenticado antes da promoção e produz a evidência
  pública pelas URLs imutáveis somente depois da mutação atômica.
- Instalador wizard amigável: seleção de disco, criação de usuário, idioma, fuso, política de senha.
- Migration de volume legacy → header-managed transparente (orquestrador já entregue em `alpha.232`).

**Entregue em `alpha.315` — preflight autenticado do updater:** a
versão corrente passa a ser inicializada com `CAPYOS_VERSION_FULL` no boot,
restaurando a proteção anti-downgrade em produção. Novos `latest.ini` assinam
`payload_size`; o downloader limita seu buffer temporário a esse tamanho, exige
comprimento exato, valida SHA-256 antes da escrita e repete tamanho/SHA-256 após
readback do cache. `update-prepare-dry-run`, `update-prepare-explain` e o caminho
futuro de apply também reabrem os bytes, em vez de confiar apenas no digest
textual de `state.ini`. Manifestos antigos sem tamanho continuam legíveis com
teto de 8 MiB. Staging/apply seguem fail-closed (`-60`): esta fatia remove falsos
positivos e reduz o segundo buffer temporário, mas não fecha o critério sem slot
A/B, readback do BOOT raw e rollback comprovado após reboot.

**Entregue em `alpha.315` — seleção segura de disco:** o instalador
UEFI deixa de escolher automaticamente o maior disco. Uma política C99 pura
calcula o plano GPT completo e exige setores de 512 bytes, ESP/BOOT e 1 GiB
mínimo de DATA antes de qualquer wipe. A UI numera apenas alvos elegíveis,
expõe `PathId`/`MediaId`/capacidade/DATA projetada, exige seleção explícita e o
token exato `ERASE`, depois revalida identidade, geometria e o mesmo plano
consumido pelo writer GPT. O smoke ISO só automatiza quando existe exatamente
um alvo elegível. Nesta fatia, o critério do wizard permaneceu aberto até o gate
VMware multi-disco registrado em `alpha.316` provar fresh install, reboot, login,
persistência e disco guard intacto.

**Entregue em `alpha.315` — first boot e desktop:** o build normal podia
reutilizar objetos de um smoke compilado com `EXTRA_CFLAGS64`; com
`CAPYOS_CAPYAI_GUI_ASYNC_SMOKE`, o probe chama `desktop_stop()` após poucos
frames, exatamente o flash seguido de shell observado. O Makefile agora compara
uma assinatura de toolchain/profile/CFLAGS/siblings e invalida artefatos de
kernel/userland na troca de variante; apenas o target de smoke pode reutilizar a
variante. A ISO oficial rejeita CAPYCFG com setup/senha preseedados e kernel com
marker desse smoke. O marker `/system/first-run.done` também passa a ser
obrigatório para considerar setup concluído e só é gravado depois da seleção de
módulos. O smoke de disco vazio exige o wizard e usa senha não-default. No
lifecycle gráfico, a sessão é religada à task adotada, o frame inicial entra no
guard de preempção e logout durante autostart retorna diretamente ao login.
Workers persistentes iniciam sem principal herdado; dispatch legacy/tipado exige
e vincula o snapshot sanitizado do caller. A release coordena CapyUI `2.24.1` e
CapyAI `0.2.0`, preservando `capy-ui-widget` 2.22, desktop-session v1 e
`capy-ai-core` artifact v0.

**Entregue em `alpha.316` — evidência fail-closed do instalador:** o smoke
ISO não pode mais declarar persistência quando o login inicia o desktop: ele
retorna obrigatoriamente ao CLI, grava/sincroniza um marker, provoca reboot e o
relê após novo login. Se o first boot reiniciar ao concluir setup/módulos, o
harness insere um boot adicional em vez de pular a escrita. O novo preflight
`make smoke-x64-qemu-installer-wizard` conecta dois discos elegíveis, escolhe o
alvo pela capacidade única e confirma o mesmo `PathId`; um guard determinístico
maior que o alvo precisa manter SHA-256 integral idêntico enquanto o alvo precisa
mudar. Imagens são criadas exclusivamente e falhas preservam a evidência sem
truncar arquivos preexistentes; a recovery key é redigida do log persistido.
Caminhos destrutivos ficam restritos a `build/ci` salvo opt-in explícito. O gate
QEMU passou no host em 2026-07-17 (dois alvos, `PathId` confirmado, install,
first boot, dois logins, reboot, marker persistente e guard intacto); o full
install networked também passou exigindo conclusão real de módulos + reboot.
O contrato equivalente para VMware Workstation gera uma VM scratch UEFI/E1000,
valida os dois discos por identidade e hash, redige a recovery key e emite um
manifesto de evidência auditável. O gate oficial passou em 2026-07-20, incluindo
fresh install, first boot, login, persistência após reboot e guard byte-idêntico.
O aceite integral da Etapa 8 continua exigindo o updater A/B assinado e os gates
externos das demais fatias; esta release fecha a fatia do instalador.

**Entregue em `alpha.317` — fundação A/B fail-closed e handoff v9:** o
formato interno v0 mantém duas cópias de 512 bytes com CRC32, geração monotônica,
campos reservados zerados e commit alternado com `write` + `flush` + readback
integral. O planner divide o BOOT oficial de 524.288 setores em duas regiões
fixas, preserva manifest/payload A em LBA relativo 0/1 e reserva os dois setores
finais para controle. Cada slot vincula header/payload LBA, capacidade, tamanho
exato, versão ASCII e SHA-256; o reopen exige a geometria fornecida pelo provider,
não confia no próprio registro. Estados `confirmed`, `pending` e
`tries_remaining` são explícitos: a seleção consome a única tentativa antes do
boot, confirmação exige slot + geração exatos e o próximo select sem confirmação
faz rollback no metadata antes de devolver o confirmed. Split-brain, mirror
pendente degradado, store vazio versus I/O, SHA ausente, versão não imprimível e
resultado pós-write indeterminado falham fechados. Nesta fatia
`update-rollback-check` permanecia incondicionalmente em `-60`, inclusive diante
do provider v0, para não promover simulação de metadata a rollback real; o
`alpha.318` o liga ao resultado durável.

O `boot_slot_store` valida snapshot estável + geometria e só aceita sobrescrever
um slot inativo em estado `EMPTY` ou `FAILED`; nesta fatia um slot `VALID` era
recusado antes de qualquer I/O por não existir ainda uma transição de invalidação
durável (o `alpha.318` fechou essa lacuna: a autorização de staging grava
`FAILED` nos dois espelhos de controle antes de tocar um byte de payload, então
restage de slot `VALID` passou a ser legal). Em seguida escreve
o payload, exige flush, relê todos os setores, recalcula SHA-256 e valida todo o
padding final antes de gravar o header v0 por último; o segundo flush/readback
valida magic, versão, LBA, capacidade, tamanho, SHA, CRC e reserved-zero. Falhas
após write viram resultado indeterminado e nunca alteram o manager confirmed.

O `boot_slot_block_provider` valida headers e arrays primary+backup, CRCs e
igualdade byte a byte entre os dois arrays, aceita somente o layout canônico
ESP/BOOT/DATA sem partições extras, exige GUIDs únicos, atributos zero e binding
exato das faixas ESP/BOOT/DATA do disco montado; então mapeia LBAs relativos do
store para o BOOT raw com bounds e flush obrigatório. O harness sparse inclui um
vetor de arrays divergentes com CRC32 colidente, prova que a divergência é
recusada e que payload/header atingem apenas o slot B absoluto enquanto A fica
intacto. O handoff v9 append-only preserva o prefixo v8 de 440 bytes e acrescenta
ranges+GUIDs de ESP/BOOT/DATA. O loader zera os 560 bytes, aceita exatamente uma
flag de identidade strict ou legacy, vincula raw/ESP/DATA ao mesmo prefixo físico
de Device Path, centraliza I/O destrutivo com `Media->IoAlign`, propaga toda falha
de `FlushBlocks`, valida o manifest BOOT sem type-punning e seleciona exatamente
um raw/handle por GUID; discos alpha.316 e anteriores com
GUIDs duplicados entram por parser legado validado, sem capability de update. O
runtime nativo enumera todos os backends, exige exatamente um fingerprint
correspondente, retém raw+DATA e revalida a mesma identidade antes do mount;
ranges 64-bit, clipping, troca de mídia e ambiguidade falham fechados.

Após mount, a capability exige raw 512/read/write, DATA+ESP estritos e flush.
O layout GPT permanece inalterado.

**Entregue em `alpha.318` — apply A/B persistente habilitado:** o flush durável
já existe nos três backends nativos (NVMe `FLUSH`, AHCI/ATA `FLUSH CACHE`/`EXT`
descoberto por IDENTIFY word 83) e é exigido pelo provider antes de qualquer
registro, então a capability deixa de ser zerada e passa a ser negada apenas por
motivo declarado (`NO_FLUSH`, `NO_CONTROL`, `CONTROL_UNKNOWN`,
`TOKEN_MISMATCH`). O handoff avança para v10: além da identidade GPT do v9, o
prefixo de 560 bytes é congelado e são acrescentados 16 bytes de token de
tentativa (`flags`, `slot`, `generation`) com combinações canônicas fechadas.
O loader é autoritativamente A/B — seleciona o slot, consome a única tentativa
com commit durável, valida header/payload/SHA-256/padding antes de carregar,
tenta o rollback quando o slot pendente não carrega e publica o token no
handoff. `kernel_main` valida esse token pelo mesmo validador puro dos host
tests e falha fechado antes de qualquer consumo.

`boot_slot_store_arm` completa o lifecycle: exige binding provider-backed, lease
exata, geração exata do staging e ausência de staging em curso, e então promove
o slot inativo `VALID` a pendente com `tries_remaining = 1`, marcando o
confirmado como `ROLLBACK`. Um segundo arm não empilha tentativas. O planner puro
`x64_storage_boot_provider_plan_stage` escolhe o slot inativo a partir do
snapshot, exige que o confirmado seja o ativo e saudável, recusa attempt pendente
ou rollback armado e limita o payload à capacidade do slot alvo. As pontes
`x64_storage_runtime_stage_boot_payload_sha256`, `_arm_boot_slot` e
`_boot_rollback_check` ligam o updater a esse store usando o mesmo snapshot para
planejar e autorizar.

O updater grava exatamente os bytes que verificou contra o manifesto assinado,
em vez de reabrir o cache num segundo passe. `update-apply` faz stage e arm como
passos explícitos: um slot gravado e não armado é recusa (`-60`), nunca sucesso.
`update-confirm-health` confirma a geração do token e só então limpa o staged
catalog; `update-rollback-check` reporta o resultado durável e desarma o staged
update quando o boot atual já é o rollback aplicado pelo loader. `update-stage` e
`update-arm on` voltam a ser operações de catálogo (`-49`/`-5`/`-10`) e nunca
tocam boot slot. A partir desta fatia `-60` significa apenas transição
persistente não comprovável: sem provider durável, geração/lease obsoleta,
payload não verificado ou commit indeterminado.

O ciclo completo — stage, arm de tentativa única, select que consome a
tentativa, confirmação durável e rollback de tentativa não confirmada — é
provado em host sobre o harness provider-backed com GPT espelhado real. O que
falta é evidência externa: um payload assinado publicado, aplicado e reiniciado
em VMware UEFI/E1000, com confirmação e rollback observados no hardware oficial.
`release-check` prova build, testes e checksums; não prova update assinado. Na
release stable `0.9.0`, o índice imutável e seus nove módulos HTTPS foram
publicados e validados remotamente por URL, tamanho e SHA-256. A release ainda
não contém `.sig`, manifestos públicos ou `latest.ini`, portanto integridade
remota não equivale à autenticação Ed25519 exigida para o update de produção. O
conjunto coordenado usa CapyUI `2.24.2`, patch de supply chain sobre `2.24.1`,
sem alterar `capy-ui-widget` v2.22, desktop-session v1 ou display-list schema 7.

**Entregue em `alpha.319` — gate do ciclo A/B assinado implementado; Etapa 8
segue ABERTA:** o critério de update deixa de depender de
execução manual no nível de ferramenta. `make smoke-x64-vmware-update-ab` (aceite
oficial) e `make smoke-x64-qemu-update-ab` (preflight) instalam a ISO oficial num
disco vazio e conduzem dois ciclos completos em quatro power cycles: manifesto
Ed25519 buscado por HTTP, payload verificado por tamanho + SHA-256, escrita no
slot inativo com autorização geracional e flush durável, consumo da única
tentativa pelo loader UEFI, confirmação de saúde persistente e — no segundo ciclo
deixado sem confirmar — rollback aplicado pelo loader e reportado pelo updater.

Historicamente, a primeira execução na `alpha.319` não passou porque expôs uma
regressão anterior à lógica de update. A investigação inicial atribuiu o fault a
uma transferência para `.rodata`; essa leitura estava errada e não deve ser
usada como diagnóstico atual.

**Corrigido na `alpha.320`:** a causa raiz era o uso da red zone SysV no loader
UEFI. Firmware e interrupções podem sobrescrever os 128 bytes abaixo de `RSP`,
corrompendo o frame antes da entrada do kernel. O loader agora usa uma pilha real
sem red zone, confirmada por `objdump`, valida o ELF, copia e compara cada
segmento e recarrega integralmente a GDT. Dois ciclos KVM focados passaram
(quatro boots com persistência). O smoke oficial ISO KVM também passou:
instalação pela ISO, boot do disco instalado e reboot persistente com
`marker:persist-ok`. O smoke CLI TCG passou em 86,2 s, com dois boots e
persistência. O smoke oficial ISO TCG, o update A/B e os gates VMware ainda não
foram executados e precisam produzir as evidências restantes.

**Corrigido na `alpha.321`:** em VMs sem COM1, a leitura da porta legado
ausente podia retornar `0xFF`; o instalador tratava esse valor como tecla,
fixava a UART como fonte e preenchia o prompt com `ÿ`. O loader agora exige um
probe loopback 16550 valido, rejeita `0x00`/`0xFF`, erros RX e bytes nao-tecla,
so fixa COM1 apos uma tecla valida e preserva uma janela limitada para EFI
ConIn. Testes host e um gate QEMU/OVMF sem `isa-serial` cobrem a regressao; o
aceite de release repete o caminho no VMware oficial.

**Candidato `0.9.1` — promoção assinada e validação VMware fail-closed:** o workflow
da tag passa a parar num draft com sete assets-base. Após a assinatura offline
dos bytes exatos, uma workflow manual exige o conjunto de 12 assets, o
fingerprint real do signer de checksums versionado no commit da tag em
`.github/release-policy/release-checksum-ed25519.sha256`, manifestos,
`latest.ini`, tag no commit exato de `main` e releases imutáveis habilitadas,
comprovadas por `CAPYOS_RELEASE_POLICY_AUDIT_TOKEN`: PAT/App fine-grained de
curta duração, limitado ao repositório e com `Administration: write`. Esse
privilégio elevado é necessário para a API expor `bypass_actors`, embora a
workflow use somente `GET`; resposta parcial falha fechado e a credencial deve
ser revogada ou rotacionada após a janela. O ruleset de tag ativo e sem bypass
bloqueia update/deletion exatamente em `refs/tags/v*`; o ruleset de branch ativo
e sem bypass cobre exatamente `refs/heads/main`, bloqueia deletion/non-fast-forward e
exige pull request. O perfil permanente solo exige exatamente zero aprovação,
squash-only, threads resolvidas e seis checks strict autenticados (`Lint`,
`Release gates`, `QEMU ISO smoke`, dois `Analyze` e `CodeQL`). Pin ausente,
placeholder, formato
divergente, resposta parcial das políticas ou uso da chave distinta do
update-agent falha fechado. Ela valida o draft autenticado e publica + marca
Latest numa única mutação; depois exige o estado imutável e repete os gates por
download público sem token. Builder e promoter compartilham um lock global
entre todas as tags; o builder recusa substituir payload depois que material
assinado foi anexado, e o promoter pode retomar apenas a revalidação da mesma
release imutável já
Latest. O ruleset de `main` prova a proteção vigente, não que o commit da tag
tenha passado historicamente por PR/review. Como o lock não cobre ações humanas,
do último upload até o término do run nenhum operador pode alterar assets, a
tag, `main`, immutable releases ou qualquer dos dois rulesets. O promoter
reconsulta as três políticas imediatamente antes do único `PATCH`.

O mesmo candidato adiciona um gate VMware sem UART/COM1 sobre uma ISO existente:
o VMX e a consulta runtime precisam provar zero dispositivos seriais, o prompt
deve permanecer byte-estavel por oito segundos, EFI ConIn recebe uma sequencia
de cancelamento valida e os discos target/guard precisam manter seus hashes. O
wizard completo continua sendo um gate separado de instalacao, login,
persistencia e reboot sobre exatamente o mesmo SHA-256.

**Release `0.9.2` — gate A/B de producao aprovado:** a publicacao imutavel
da `0.9.1` confirmou os materiais Ed25519 e a rota Latest, mas revelou a
invariante de bootstrap da nova ancora: a `0.9.0` possui o pin anterior e a
`0.9.1` nao pode atualizar para si mesma. O novo modo VMware usa a ISO `0.9.1`
publicada como predecessor, recusa chave privada/flags lab, valida assinatura,
URLs, tamanho, hashes e versoes dos assets publicos da `0.9.2`, e falha se o
banner lab aparecer. Para respeitar o anti-downgrade, o primeiro ciclo fica sem
confirmacao e prova rollback; ja no predecessor restaurado, o mesmo release e
reaplicado e confirmado.

A `0.9.2` foi promovida como Latest imutavel e o gate final passou em 2026-08-29
no VMware Workstation 26.0.0 build 25388281, run `d87affe8b077`. O manifesto v2
registra quatro boots, `rollback-then-confirm`, os dois arms no slot 1,
reaplicacao via cache verificado com digest recalculado, confirmacao de saude e
recusa de equal release. A ISO predecessora tem SHA-256
`14f06f0c2127eb5547395e32cd56e53699b31ef90766e282b5780809043cf51c` e o
payload publicado tem SHA-256
`a3de2e5e0fbc21cef9d797c879202cd5e75f78bb06ca69a5c77585c97c47e5ee`.
O bootstrap estatico derivado do VMnet8 prova compatibilidade ambiental da
`0.9.1`, nao DHCP nela; o E1000/DHCP nativo da `0.9.2` foi provado
separadamente pelo gate lab. Os gates do mecanismo tambem passaram em quatro
boots VMware e quatro boots QEMU/OVMF; `release-check`, ISO oficial e checksums
passaram sem material de laboratorio. Com essa evidencia, a Etapa 8 esta
concluida.

Como a chave dedicada de produção do `latest.ini`/update-agent é offline-only e
nunca entra em runner automatizado, cada execução de laboratório gera um par
Ed25519 descartável específico para esse manifesto e compila o kernel com
`CAPYOS_UPDATE_LAB_TRUST_KEY_HEX`; ele é distinto da chave que assina os
checksums da release. O mesmo flag pina o catálogo em
`CAPYOS_UPDATE_LAB_MANIFEST_URL` e libera `payload_url` `http://`, porque a pilha
TLS do kernel sempre verifica o peer e um servidor hermético não apresenta
certificado publicamente confiável. Um único switch controla as três relaxações.
O kernel de laboratório é fail-closed por construção: hex malformado não cai de
volta na chave de produção, `iso-uefi` recusa o ELF fora do próprio target de
smoke, `release-check` reprova qualquer kernel de release que carregue o banner
`[lab] update trust anchor overridden` e o fingerprint de variante invalida
kernel+userland ao voltar para a build oficial. O que permanece como passo de
operador é a custódia das duas chaves oficiais: anexar os cinco materiais
offline e repetir o roteiro numa instalação oficial
([`../../operations/etapa-8-signed-update-playbook.md`](../../operations/etapa-8-signed-update-playbook.md), §4).

Observabilidade que faltava para diagnosticar o `-60`:
`x64_storage_boot_provider_reason_label` nomeia as nove recusas do provider,
`print-boot-slot` imprime `Boot provider: ready=/reason=` e o boot log ganha
`[boot] A/B attempt slot=/state=/generation=` derivado do token validado — a
decisão A/B do loader sai pela console de firmware, que o contrato VMware mantém
fora da COM1, então o kernel reafirma o token no log que ele mesmo controla.
Correções pareadas: `update-rollback-check` decidia a linha `[ok]` por `rc > 0`,
que o agente nunca retorna, e por isso anunciava "nenhum rollback pendente"
logo após um rollback real (novo campo `rollback_applied`); `http_get` mandava
todo host para o resolvedor e falhava com `HTTP_ERR_DNS` em URL com IP literal
(novo `http_parse_ipv4_literal`, estrito e host-testado); e os textos de ajuda de
`update-prepare`/`update-stage`/`update-apply` ainda diziam "indisponível",
desatualizados desde o `alpha.318`.

### Critérios de aceite

- [x] Smoke VMware+E1000 real passa no host oficial provisionado.
- [x] Update HTTPS baixa, valida e aplica payload assinado no slot inativo com
  autorização geracional + flush durável; UEFI consome token de tentativa e o
  ciclo pós-reboot comprova health confirmation e rollback.
  *(Comprovado no run VMware de produção `d87affe8b077`, em quatro boots, pelo
  manifesto v2 sanitizado: HTTP 200/TLS/assinatura, payload publicado com
  SHA-256 `a3de2e5e0fbc21cef9d797c879202cd5e75f78bb06ca69a5c77585c97c47e5ee`,
  apply no slot 1, tentativa consumida, rollback,
  reaplicação do cache verificado com novo hash, confirmação de saúde e recusa
  da mesma versão. O bootstrap estático da `0.9.1` é uma adaptação ambiental;
  o E1000/DHCP nativo da `0.9.2` tem prova separada no gate lab.)*
- [x] Instalador wizard completa fresh install + reboot + login + persistência.

### Gates externos recomendados

- `make smoke-x64-vmware-installer-wizard`.
- `make smoke-x64-vmware-update-ab` — gate VMware do mecanismo A/B com chave
  descartável e endpoint hermético de laboratório; `make
  smoke-x64-qemu-update-ab` como preflight e `make update-ab-selftest` (dentro
  de `release-check`) como contrato host. Esse target não usa as chaves nem as
  URLs públicas de produção.
- `make smoke-x64-vmware-update-ab-production-existing-iso` — aceite oficial
  pos-promocao com a ISO predecessora publicada, hash pinado e assets publicos;
  recusa qualquer chave privada ou flag de laboratorio.
- `make release-check` como baseline de build/checksums; este target não prova
  payload assinado nem apply A/B, mas reprova um kernel com âncora de
  laboratório.
- Passo de operador com as duas chaves offline: anexar ao draft `.sig`, chave
  pública, os dois manifestos públicos e `latest.ini` (o `capyos64.bin` já é um
  dos sete assets-base), executar a promoção dos 12 assets e, numa instalação
  oficial pós-promoção, aplicar sem confirmar e observar o rollback; depois,
  ja no predecessor restaurado, reaplicar o mesmo release e executar
  `update-confirm-health`.

### Robustez de entrega de módulos (follow-up não-bloqueante, registrado em alpha.286)

O bug crítico do `alpha.286` (instalação completa não baixava nenhum módulo por
inversão de byte-order no `connect`) expôs uma fragilidade estrutural na entrega
de módulos, independente daquele fix pontual:

- O índice default do first-boot continua sendo um **pin de release explícito em
  C** (`CAPYOS_DEFAULT_MODULES_INDEX_URL` em
  `src/config/first_boot/modules.c`), agora alinhado ao candidato `0.9.2`; o
  `version-audit` impede drift entre `VERSION.yaml`, Makefile e runtime. O
  contrato gerado possui exatamente nove entradas HTTPS únicas, com tamanho e
  SHA-256. A publicação dos assets e a verificação remota continuam obrigatórias.
- O caminho real de download de módulos (DNS + TLS + redirect GitHub ->
  release-assets) **não é exercido pela CI** (`smoke-x64-iso` usa `profile=basic`
  + SLIRP `restrict=on`), então uma quebra de transporte passa verde — foi
  exatamente o que deixou o byte-order bug escapar por ~17 alphas.

**Direção proposta (resolver no _publish_, não em runtime no kernel):** cada
manifesto declara `provides_abi` / `abi_version` + faixa de core suportada; o
agregador `tools/scripts/build_modules_index.py` **resolve, no momento da
publicação**, a versão mais nova compatível por _token de ABI_ e emite um índice
**assinado e endereçado por token**; o SO declara apenas seu token de
compatibilidade (sem versão de módulo hardcoded) e busca o índice
correspondente; uma **guarda anti-drift no `version-audit`/CI** falha se o
pin/token divergir da `compatibility-matrix`. Mantém a postura fail-closed
(resolve a mais nova *assinada + compatível + known-good*, nunca a mais nova
cega) — é onde o signer Ed25519 do CapyAgent (P0) finalmente paga. Complemento:
um gate de regressão de download real de módulos (networked full-install) como
opt-in, já que foi a reprodução networked-full-install que pegou o `alpha.286`.

Não-bloqueante para a Etapa 6; encaixa no fechamento da Etapa 8 (pipeline de
release/instalador) e na Etapa 9 (package manager / ABI estável).

## 12. Etapa 9 — Package manager + SDK + ABI estável

**Objetivo:** permitir apps fora da imagem base e que terceiros publiquem software para CapyOS.

**ROI:** alto (médio-prazo) — ecossistema cresce sem releases monolíticas.

**Status:** concluída e publicada em 2026-09-04.
O resolver desacoplado, índice assinado v2, pkgd/CLI, Software Center, aplicação
atômica e SDK estão in-tree; QEMU e VMware validaram instalação FULL e
persistência após reboot. A release `0.10.0+20260904` foi promovida
como Latest imutável com o índice agregado `modules-capyos-base-v3`.

### Entrega antecipatória (capypkg adapter alpha)

Publicado antes do gate oficial da Etapa 9 para reduzir risco de
integração futura. Não conta como progresso desta etapa; serve apenas
de fronteira estável para o resolver externo plugar quando a etapa
abrir.

> **Atualizacao alpha.276 (verifier Ed25519 registrado):** o slot de verificacao
> de assinatura do capypkg deixou de ser NULL -- `src/services/capypkg/capypkg_signature.c`
> liga o `ed25519_verify` auditado do kernel ao gate de assinatura e o binder do kernel
> o registra via `capypkg_set_signature_verifier`. Continua **fail-closed** em producao:
> nenhum trust anchor e pinado por padrao (a chave de TESTE do KAT nunca e pinada), entao
> repos `signed` ainda recusam com `CAPYPKG_ERR_SIGNATURE`. Host-validado contra o KAT
> cross-repo congelado. Falta, para install signed user-facing: pinar a chave de release
> offline real + KAT externo do signer do CapyAgent.

- **Código:** `src/services/capypkg/` (4 TUs runtime, todos < 900 LOC),
  `include/services/capypkg.h` (API pública), adapter de kernel em
  `src/arch/x86_64/kernel_services.c` (binding VFS + HTTPS).
- **Supervisor:** `SYSTEM_SERVICE_CAPYPKG` enumerado em
  `service_manager` e registrado no target `FULL`.
- **CLI:** 9 comandos tri-língua em `src/shell/commands/system_control/capypkg_commands.c`
  (`pkg-list`, `pkg-info`, `pkg-fetch`, `pkg-install`, `pkg-remove`,
  `pkg-update`, `pkg-source-list`, `pkg-source-add`, `pkg-source-remove`).
- **Testes:** 28 casos host-side em `tests/services/test_capypkg.c`,
  rodáveis via `make test-capypkg` (focado) ou `make test` (agregado).
  Cobertura inclui regressões para prefix-bypass de install_root,
  segmentos `..`, alfabeto restrito do `name` e dos `depends`,
  overflow de `payload_size`, reset de `any_repo_signed` em
  transição signed→unsigned, skip de entry malformada em manifests
  multi-entry, rejeição de ANSI escape (control bytes) em fields de
  manifest e em `pkg-source-add`, e dois testes diretos de klog
  audit messages.
- **Audit trail:** klog `[audit] [capypkg] …` em todas as mutações
  de pacote/repo. Install: success (`payload-sha256 verified;
  package installed`) e 8 variantes WARN distintas (dependência
  ausente/ciclo, dependência falhou downstream, fetch falhou,
  sha256 mismatch, assinatura falhou, write falhou, quota
  exhausted, db persistence falhou). Remove: success, payload
  removal falhou (entry ainda droppada), persistência falhou.
  Repository: add/update/remove com variante de persistência
  falhou em cada. INFO emitido apenas quando a mutação
  in-memory também persistiu; WARN em toda branch de falha.
- **Política de segurança:** HTTPS-only no transporte, SHA-256
  obrigatório, signature gate fail-closed (verificador Ed25519
  externo via `capypkg_set_signature_verifier`), `install_root`
  restrito a `/var/capypkg` ou `/opt/`, zero execução de payload
  pelo adapter.
- **Doc canônico:** `docs/architecture/capypkg-adapter.md` registra
  fronteiras, seams pluggáveis, lifecycle, formato de manifest e
  roadmap futuro (streaming download, ledger persistente, sandbox
  loader).

### Entregáveis

- Integração do formato `.capypkg`/manifest/resolver desenvolvido por contrato desacoplado.
- `pkgd`, CLI `pkg` e app Software Center gráfico.
- ABI estável documentada em `include/`.
- SDK headers, samples e guia de build.
- Aplicador CapyOS de plano de instalação/rollback sobre filesystem real.

### Critérios de aceite

- [x] Instalar, listar, atualizar e remover pacote sobrevive reboot.
- [x] ABI pública tem versionamento e política de compatibilidade.
- [x] App Software Center instala um pacote via UI sem CLI.
- [x] Resolver/manifest ficam host-testáveis fora do sistema; CapyOS só aplica plano validado.
- [x] Verificador Ed25519 do `CapyAgent` plugado no adapter via
      `capypkg_set_signature_verifier` antes do primeiro `pkg-install`
      real; até lá, repos `signed` permanecem fail-closed.

Evidência local de aceite: `make smoke-x64-iso-local-modules` e
`make smoke-x64-vmware-pkg-install` passaram com perfil FULL, reboot e
persistência; o manifesto VMware usa o contrato
`capyos-installer-wizard-evidence-manifest-v4`.

### Gates externos recomendados

- `make smoke-x64-vmware-pkg-install` (novo).

## 13. Etapa 10 — Áudio + multimídia básica

**Objetivo:** habilitar áudio de sistema e ampliar Media Player para playlist e reprodução real. Vídeo software simples entra aqui como bônus opcional.

**ROI:** alto — multimídia é uso diário do desktop comum (música, calls leves, vídeos curtos).

### Entregáveis

- Driver Intel HDA + AC97 + USB Audio class (ao menos um deles validado em VMware).
- Mixer de sistema + controle por app.
- Decoders de áudio: WAV nativo, OGG/Vorbis ou MP3 por contrato de codec puro ou library vendorizada aprovada.
- App Media Player evolui para suportar playlist e visualização básica.
- Vídeo software simples (decode 1 codec leve em resolução baixa) opcional, somente se o codec tiver limites/fuzz/golden tests.

### Critérios de aceite

- [x] Reprodução de WAV/OGG sem stutter perceptível em VM oficial.
- [x] Mixer permite ajuste de volume global e por app.
- [x] Falha de driver de áudio não derruba o sistema.
- [x] Codec puro não acessa FS/rede diretamente e respeita limites de memória/tempo.

Aceite local: [evidência renovada de 2026-10-02](../../operations/etapa10-acceptance-20261002.md).
VMware validado por captura PCM real em dois boots, além de QEMU HDA/AC97/USB,
falha contida, testes completos e sanitizadores. Não equivale a release publicada.

### Gates externos recomendados

- `make smoke-x64-vmware-audio-playback-roundtrip` (novo).

## 14. Etapa 11 — WiFi + power management + suspend/resume

**Objetivo:** habilitar uso real fora da VM oficial: WiFi, ACPI battery, suspend/resume. Sem isso o sistema não roda em laptops/desktops modernos.

**Entrega local 11A (2026-11-17):** descoberta RSDP/XSDT/RSDT/FADT/DSDT
validada, acesso limitado a recursos SystemIO, leitura do PM timer e comando
`power-status`. 277 verificacoes focadas com sanitizadores, suite host, build
e dois boots em cada ambiente (QEMU e VMware) aprovados.
Gates do loader sem UART (QEMU/VMware) e instalacao limpa basic/core com
reboot/persistencia no VMware tambem passaram na mesma ISO.
[Artefatos, hashes, reproducao e limites](../../operations/etapa11-acpi-power-20261117.md).
Esta fundacao nao fecha os criterios de bateria, WiFi ou suspend abaixo.

**Entrega local 11B + 11C (2026-12-07):** descoberta estendida (`DSDT` + ate 16 `SSDT`s + `ECDT`), indexador e avaliador AML ACPI 6.6 limitado (`SystemIO`, `EmbeddedControl`, `SystemMemory` fail-closed), driver EC somente leitura (`PNP0C09`/`ECDT`), provedores reais de `PNP0C0A` (`_STA`/`_BIF`/`_BIX`/`_BST`), `ACPI0003` (`_PSR`) e `ThermalZone` (`_TMP`/`_CRT`/`_HOT`/`_PSV`), `power-status` atualizado e badge de bateria no tray do `CapyUI` (`desktop.c`, `taskbar.c`, `taskbar_display_list.c`). Validado com 358 checks focados ASan/UBSan (`acpi_tables` 269, `acpi_aml` 14, `acpi_ec_battery` 41, `taskbar_battery_tray` 16, `uefi_acpi` 15, `acpi_ssdt_fixture` 3), `CapyUI validate + lint-desktop-session`, `make test TOOLCHAIN64=elf`, build `all64`/`iso-uefi`, dois boots QEMU sem hardware (indisponibilidade honesta), dois boots QEMU com `-acpitable` SSDT lendo `SystemIO` `0x0608` ao vivo (bateria/AC/thermal atualizando entre amostras) e dois cold boots no VMware Workstation (`Total running VMs: 0`). [Artefatos, hashes, logs e limites](../../operations/etapa11b-acpi-aml-battery-20261207.md).

**Entrega local 11D (2026-12-09):** descoberta validada de `FACS` / `pm1a_event` / `pm1b_event`, extracao de `_S3_`, selecao de pagina baixa de wake (`0x10000..0x8F000`), trampolim real->protected->long (`s3_wake.S`), save/restore de registradores de sistema/MSRs/FXSAVE/TSS, retomada PIC/timer e restauracao de PCI `BAR5` / portas AHCI (`ahci_resume`). Validado em QEMU/OVMF com `QMP SUSPEND` -> `system_wakeup` -> `WAKEUP` -> shell interativo sem reboot, escrita `/tmp/s3_after.txt` pos-S3 e persistencia apos reboot frio (`smoke-x64-qemu-acpi-s3`), ASan/UBSan (`37` checks `[acpi-s3]`) e suite `make -j8 test` completa. [Artefatos, hashes e limites](../../operations/etapa11d-acpi-s3-suspend-20261209.md).

**Entrega local 11E (2026-12-10):** stack IEEE 802.11 (`wifi_80211.c`, `wifi_core.c`), cifra CCMP-128 AEAD com protecao anti-replay PN 48-bit (`wifi_ccmp.c`), criptografia WPA2-PSK/WPA2-SHA256 via BearSSL (`wpa_crypto.c`: PBKDF2-HMAC-SHA1 RFC 6070, PRF-384, KDF-SHA256-384, AES-128-CMAC RFC 4493, AES Key Wrap RFC 3394), WPA3-SAE NIST P-256 Group 19 Dragonfly (`wpa3_sae.c`), supplicant EAPOL-Key 4-way handshake (`wpa_supplicant.c`), driver PCIe Realtek RTL8821CE/8822BE/8822CE (`rtl8821ce.c`) com diagnostico de WiFi nao suportado e sonda fail-closed, comandos `wifi-status`/`wifi-scan`/`wifi-connect`/`wifi-disconnect` (`network_wifi.c`), binario ring-3 `capywpa.elf` (`make capywpa-elf`) e port nativo dos gates VMware Workstation 26.0.1 para Linux (`AF_UNIX` serial + `os.path.abspath`, `smoke_x64_vmware_installer_no_uart.py`, `smoke_x64_vmware_installer.py`, `smoke_x64_vmware_acpi_s3.py --mode host-suspend` e `smoke_x64_vmware_wifi_cli.py`). Validado com `make test-wifi` (ASan/UBSan), `make -j8 test`, `make all64 iso-uefi manifest64`, `audit_source_layout.py --strict`, QEMU ACPI S3 e gates VMware ao vivo no Linux. [Artefatos, hashes e limites](../../operations/etapa11e-wifi-wpa2-wpa3-vmware-20261210.md).
**Pendencia documentada:** o teste em hardware fisico real com bateria/S3 e adaptador WiFi RTL8821CE over-the-air permanece pendente de hardware fisico (no VMware Workstation 26.0.1 UEFI + virtualHW 22, o DSDT omite `_S3_` mesmo com `acpi.s3.disable = "FALSE"`, validando suspend/resume de sessao via `--mode host-suspend`, enquanto ACPI S3 guest permanece comprovado em QEMU/OVMF). A Etapa 12 continua aguardando aceite em hardware fisico ou revisao de promocao da Etapa 11.

**ROI:** muito alto — exigência para uso fora do laboratório.

### Entregáveis

- Stack 802.11 mínimo: ao menos um driver WiFi popular (RTL8821CE ou Intel iwlwifi se viável).
- WPA2/WPA3 supplicant userland.
- ACPI battery + thermal monitoring básico.
- Suspend-to-RAM (S3) inicial em VMware e máquina real onde viável.

### Critérios de aceite

- [ ] WiFi conecta a rede WPA2 com DHCP funcional.
- [ ] ACPI battery aparece no system tray com nível atualizando (em 11B+11C: comprovado em host ASan/UBSan + QEMU `-acpitable` SSDT ao vivo; teste em hardware fisico real explicitamente bypassado/adiado pelo operador em `2026-12-07`, permanecendo como pendencia documentada ate validacao em laptop fisico).
- [ ] Suspend/resume preserva sessão em VMware.

### Gates externos recomendados

- `make smoke-x64-vmware-wifi-dhcp-roundtrip` (novo) com WiFi via passthrough quando disponível.
- `make smoke-x64-vmware-acpi-battery-readout` (novo).

## 15. Etapa 12 — JS engine sandboxed

**Objetivo:** habilitar web dinâmica sem comprometer isolamento. Browser da Etapa 7 ganha JavaScript com bridge DOM controlada e budget de execução.

**ROI:** alto — abre a web realmente moderna; sem JS muitos sites úteis não funcionam.

### Entregáveis

- Decisão QuickJS vs CapyJS subset como projeto desacoplado ou engine integrada por contrato (**decisão adotada:** **CapyJS** em `CapyBrowser v0.7.0`, C11 freestanding pure-arena sem libc `malloc`/POSIX/syscalls; eventuais ports pesados de engines/browsers externos ficam diferidos para o **Horizonte Pós-1.0** via camadas opcionais em userland).
- Bridge DOM controlada e budget de execução no sistema base (`capy-js-dom-bridge` ABI v1 + capability bitmask + allow-list de atributos + `browser_pipeline` / `capygfx`).
- Sem syscalls diretas a partir do script (estruturalmente garantido por ausência de headers/símbolos OS em `CapyBrowser/src/js/`, auditado via `nm -u`).

### Critérios de aceite

- [x] Script básico altera título/DOM permitido (`document.title`, `getElementById`, `textContent`, `setAttribute` allow-listed refletidos na display-list).
- [x] Loop infinito é interrompido por budget (`CAPY_JS_ERR_BUDGET_STEPS`, `BUDGET_DEPTH`, `BUDGET_MEMORY`, `BUDGET_MUTATIONS`).
- [x] Página com JS hostil não escapa do sandbox (`eval`, `Function`, `syscall`, `process`, `document.cookie`, `__proto__`, `innerHTML`, `onclick`, `javascript:`/URLs perigosas bloqueados com `CAPY_JS_ERR_SANDBOX` sem mutações).
- [x] Engine JS não acessa syscalls diretamente; toda capacidade passa por bridge versionada (`capy-js-dom-bridge` ABI v1 + `nm -u` limpo).

### Gates externos recomendados

- `make smoke-x64-vmware-browser-js-dom` — **APROVADO** em VMware Workstation 26.0.1 (`[smoke] browser-media ready` + `[smoke] browser-js-dom ready`) e QEMU/OVMF (`make smoke-x64-qemu-browser-js-dom`), além das suítes (`make test-browser-js-dom`, `make test-browser-media`, `CapyBrowser v0.8.0` `make release-check`, `CapyCodecs v0.2.0` `make validate`). Evidências em [Etapa 12](../../operations/etapa12-capyjs-sandbox-20261210.md) e [Etapa 12B](../../operations/etapa12b-browser-rich-media-video-20261210.md).

## 16. Etapa 13 — Instalador & Provisionamento Paralelo de Alta Velocidade + UI de Downloads Detalhada

**Objetivo:** eliminar a espera sequencial durante a instalação e o provisionamento de módulos (`capypkg` e chunks do FunctionGemma), baixando múltiplos arquivos em paralelo com uso eficiente da banda e oferecendo ao usuário uma lista viva, clara e detalhada de tudo que está acontecendo em tempo real.

**ROI:** altíssimo — resolve diretamente o principal gargalo percebido de instalação e primeira inicialização, além de criar a infraestrutura assíncrona que alimentará o gerenciador de pacotes nativo e atualizações futuras.

### Entrega no instalador e no primeiro boot

- O pool HTTPS usa quatro workers por padrão e aceita configurações de dois a seis.
  Cada worker pode reutilizar a conexão TLS com HTTP keep-alive quando o servidor permite.
- Pacotes e chunks passam por staging em streaming no CapyFS v3, com SHA-256 incremental.
  A instalação valida o índice assinado e o manifesto do pacote. O modelo só é ativado
  após a verificação dos 149 chunks.
- Falhas transitórias têm quatro tentativas por transferência, com esperas de 1, 2 e
  4 segundos. A retomada usa HTTP Range. Se o servidor responder com o objeto inteiro,
  o pool reinicia o staging e o hash do item. Uma falha persistente bloqueia a conclusão
  do perfil selecionado e o assistente oferece nova tentativa ou retorno ao perfil básico.
- O painel mostra o estado e os bytes de cada pacote e de cada chunk, além de velocidade
  agregada, ETA, workers ativos e contagem por estado. A atualização redesenha as
  regiões alteradas do framebuffer. A integração da fila no desktop segue em
  [Central de Software e Atualizações](#19-etapa-16--ecossistema-nativo-autônomo-capylang-runtime-sdk-nativo-v1-e-maximização-de-hardware).

### Critérios de aceite do instalador

- [x] Instalação Full baixa pacotes e chunks em paralelo, mantendo as verificações Ed25519 e SHA-256.
- [x] O pool superou a meta de 2,5× sobre o modo sequencial com múltiplos arquivos e latência simulada. Foram 4,00× com oito arquivos, quatro workers e 250 ms por requisição.
- [x] A fila mostra progresso individual, atividade dos workers e o resumo global no QEMU e no VMware. O teste host confirma que quadros idênticos dispensam escrita no framebuffer.
- [x] Interrupções e falhas transitórias injetadas exercitam retomada e backoff. O cenário com digest inválido bloqueia a ativação e reaproveita os chunks verificados na próxima tentativa.

Os comandos, configurações dos hypervisores, hashes e capturas estão no
[registro de aceite de 2026-12-11](../../operations/etapa13-installer-parallel-20261211.md).

---

## 17. Etapa 14 — SMP Multicore, Containers por Aplicação e Reserva Obrigatória Anti-Travamento (Core + Desktop QoS)

**Objetivo:** extrair performance real de todos os núcleos da CPU e eliminar estruturalmente qualquer travamento do sistema ou da interface gráfica causados por aplicações pesadas ou mal-comportadas — garantindo por projeto que o núcleo e o desktop tenham recursos fisicamente reservados e que qualquer app possa ser encerrado instantaneamente pelo usuário.

**ROI:** máximo — é a fundação de estabilidade e responsividade de nível sistema operacional maduro; sem isso, qualquer aplicativo com pico de CPU ou vazamento de RAM trava o mouse, o compositor e o comando de fechar janela, exatamente o problema que se quer erradicar.

### Inicialização SMP entregue

O kernel descobre os processadores pelo MADT e confirma cada AP por IPI
depois de inicializar sua pilha, GDT e TSS. O boot com 2 e 4 vCPUs passou
no QEMU e no VMware. A entrega seguinte adicionou filas por CPU, preempção local
e balanceamento de trabalho de kernel, com a decodificação de áudio como
primeiro consumidor. As filas também executam o navegador e seus descendentes
em Ring-3, com chamadas de sistema, faltas de página e drivers no BSP.
Em seis inicializações com quatro vCPUs, dez aplicativos, duas faixas e
uma página HTTP controlada, o intervalo do cursor sintético e a duração da
pintura ficaram abaixo de 16 ms no QEMU e no VMware. Ainda falta validar
a latência física e a carga hostil prolongada com isolamento por contêiner.
[Inicialização SMP](../../operations/etapa14-smp-x86-64-20261211.md) ·
[Escalonamento e responsividade](../../operations/etapa14-escalonamento-multicore-20261212.md).

### Arquitetura de Isolamento e Reserva (4 Tiers QoS + Containers)

1. **SMP Multicore Real (`arch/x86_64/smp` + `scheduler`):**
   - Descoberta completa via ACPI `MADT` (`LAPIC` por núcleo + `IOAPIC` + interrupções IPI), inicialização de *Application Processors* (APs) com pilhas/TSS/GDT isoladas por CPU.
   - Filas de execução por núcleo (*per-CPU runqueues*), rebalanceamento leve consciente de cache e afinidade de IRQs de storage/rede/input.
   - Sincronização granular (spinlocks curtos sem estrela única global; preempção limpa em kernel e Ring-3).
2. **Hierarquia Obrigatória de 4 Tiers (CPU + Memória):**
   - **`Tier 0 — CORE_CRITICAL`:** kernel, drivers críticos de disco/rede, roteador de interrupções, alocador físico, watchdog de responsividade e manipulador de encerramento de emergência. Possui reserva física intocável (`core_reserve_ram`, ex.: mínimo `64 MiB` + tabelas críticas) e prioridade absoluta de CPU.
   - **`Tier 1 — DESKTOP_INTERACTIVE`:** compositor `CapyDisplay`, thread de despacho de entrada (teclado/mouse/HID), shell de sessão `CapyUI` (menu superior, dock, gerenciador de janelas) e o utilitário **Forçar Encerramento / Monitor do Sistema**. Recebe reserva física obrigatória (`desktop_reserve_ram`, dimensionada pela resolução e superfícies ativas do sistema) + orçamento garantido de CPU interativa (`>= 20%` por ciclo ou núcleo dedicado / preempção imediata em `< 1 ms` quando há eventos de input/compositor pendentes).
   - **`Tier 2 — APP_CONTAINER` (`capy-container-v1`):** todo aplicativo aberto pelo usuário executa dentro de um **container de aplicação próprio** com:
     - espaço de endereçamento virtual privado e alocador de memória Ring-3 nativo completo (`vmm_user_map` / `unmap` / `protect` por demanda);
     - cota rígida de memória física/virtual (`max_ram_bytes`) e limite de páginas compartilhadas de superfície;
     - peso e teto de CPU (`cpu_shares` / `cpu_quota_pct`, impedindo que um loop 100% em um app faminto tire ciclos do `Tier 0/1`);
     - tabela isolada de handles/FDs, limites de janelas/timers, política de acesso ao VFS (`capability` de pasta/arquivo) e namespace de IPC próprio.
   - **`Tier 3 — BACKGROUND_WORKER`:** indexação, downloads em segundo plano, pré-carregamentos e worker sob demanda do `CapyAI` (sempre abaixo do `Tier 1` e do app em foco, com teto estrito de RAM liberável).
3. **Mecanismos Determinísticos Anti-Travamento:**
   - **OOM Seletivo por Container:** se um app atingir sua cota (`max_ram_bytes`) ou houver pressão de memória no pool de usuário, o kernel **recusa alocações apenas daquele container ou encerra exclusivamente o container infrator**; os pools de `Tier 0` e `Tier 1` nunca são violados.
   - **Detector de Travamento de UI (*Heartbeat Watchdog*):** o compositor monitora resposta ao evento `PING` de cada janela de container; janelas que não respondem por `> N ms` são marcadas visualmente sem congelar o arrasto/fechamento pelo gerenciador de janelas.
   - **Forçar Encerramento Garantido (`< 100 ms`):** comando direto de teclado (`Ctrl+Alt+Esc` / modal de Forçar Encerramento no `Tier 1`) ou botão no Monitor do Sistema derruba o container inteiro (`SIGKILL`/teardown atômico do processo + threads + superfícies + FDs + páginas virtuais), recuperando 100% dos recursos imediatamente.
4. **Primitivas Nativas de Concorrência e I/O de Alto Desempenho:**
   - Threads nativas Ring-3 (`capy_thread_create`/`join`/`exit`), espera/acordar em endereço de usuário (`capy_wait`/`capy_wake`), fila nativa assíncrona de eventos multi-fonte (`capy_eventq_*`, unificando rede, IPC, janela e timers sem *busy-wait*), e drivers NVMe/AHCI não-bloqueantes.

### Critérios de aceite (fechados em `0.16.0+20261213`)

- [x] O sistema inicializa os núcleos virtuais configurados nos perfis de 2 e 4 vCPUs do QEMU e do VMware.
- [x] As filas de trabalho de kernel completaram três lotes sob carga em quatro vCPUs com preempção e migração no QEMU/KVM e no VMware.
- [x] Executar processos Ring-3 concorrentes nos três APs do QEMU/KVM e do VMware com quatro vCPUs.
- [x] Ampliar a distribuição de processos e verificar a estabilidade sob carga prolongada (QEMU e VMware 4 vCPUs, 10 apps + 2 faixas + página HTTP de 1.200 parágrafos + carga multicore).
- [x] **Teste hostil anti-travamento:** container com workload `CPU-burn` + `RAM-bomb` até exceder a cota + flood de eventos de UI mantém latência de cursor e compositor `Tier 1` `< 16 ms` (`cursor=12.79 ms` / `paint=2.73 ms` em QEMU; `cursor=6.46 ms` / `paint=2.00 ms` em VMware), sem afetar outros containers nem o núcleo.
- [x] Ao acionar **Forçar Encerramento** sobre container travado/abusivo (`Ctrl+Alt+Esc` ou aba Containers no Gerenciador de Tarefas), todos os recursos retornam a `0` de vazamento em `< 100 ms` (`1.888 us` no QEMU; `37 us` no VMware).
- [x] OOM seletivo de container preserva integralmente `Tier 0` (Core) e `Tier 1` (Desktop) com erro diagnosticável (`[ok] qemu/vmware: OOM/Core/Desk protected`).

[Evidência consolidada da Etapa 14](../../operations/etapa14-containers-antifreeze-20261213.md) ·
[Inicialização SMP](../../operations/etapa14-smp-x86-64-20261211.md) ·
[Escalonamento e responsividade](../../operations/etapa14-escalonamento-multicore-20261212.md).

### Gates externos recomendados

- `make test-container-quotas` e `make test-smp-scheduler` (ASan/UBSan + modelo formal de reserva de páginas e quotas).
- `make smoke-x64-vmware-smp-stress` (stress multi-core em VMware Workstation com 4 vCPUs).
- `make smoke-x64-vmware-antifreeze-container` (dispara container hostil CPU+RAM no desktop vivo, verifica responsividade do `Tier 1`, dispara Force-Quit e valida reclaim integral de RAM).

---

## 18. Etapa 15 — Motor Gráfico Nativo de Alta Performance (`CapyDisplay 2.0`) & Fundação Visual Moderna para `CapyUI`

**Objetivo:** entregar um compositor e pipeline gráfico nativo 100% próprio, rápido e visualmente refinado — capaz de sustentar a autonomia estética e organizacional do `CapyUI` inspirada nos sistemas **macOS** modernos (vidro fosco, profundidade, barras globais, dock vivo, controles organizados e animações fluidas a 60 FPS) **sem depender de Wayland, Mesa, Linux ou qualquer pilha externa**.

**ROI:** altíssimo — eleva drasticamente a percepção de qualidade, organização e fluidez no uso diário sem importar milhões de linhas de complexidade externa.

### Entregáveis

- **Compositor Retido por Camadas (`capy-compositor-v2`):**
  - Árvore de camadas compositoras com *triple buffering*, sincronização por *frame pacing* / VSync e recálculo estrito apenas de *damage regions* sujas.
  - Primitivas nativas aceleradas:
    - *alpha blending* pré-multiplicado com gamma correto;
    - cantos arredondados anti-serrilhados (*SDF / analytic AA*);
    - ***backdrop blur* (vidro fosco / *vibrancy*)** em tempo real cacheado por região para menus, dock, painel de controle e janelas translúcidas;
    - sombras suaves de profundidade (*elevated drop shadows*) e bordas de contraste nítidas;
    - transformações 2D suaves (escala, translação, opacidade interpoladas no compositor para abertura/minimização/troca de espaços).
  - Tipografia nítida multi-tamanho e anti-serrilhada com cache de glifos no compositor.
- **Backend Dual GPU Nativa + SIMD Multi-Core (`capy-gpu-v1`):**
  - Caminho acelerado nativo **VirtIO-GPU** (2D resource flush + DMA scanout e comandos nativos sem Mesa/DRM Linux) e suporte a framebuffer UEFI GOP *write-combining* (WC MTRR/PAT) de alta vazão.
  - Pipeline de composição software vetorizado por tiles usando **SSE2 / AVX2** distribuído entre núcleos SMP (`Tier 1`), garantindo visual e fluidez excelentes em VMware, Hyper-V e hardware sem driver 3D dedicado.
- **Evolução Autônoma do `CapyUI` (`capy-compositor-v2` + `capy-ui-widget v3`, 100% no repo `CapyUI`):**
  - Organização e linguagem visual inspirada no macOS moderno mantendo identidade CapyOS:
    - **Barra de Menu Global no Topo** (menu da app em foco + relógio + bateria/rede/som + botão de Busca/AI + Central de Controle unificada com brilho, volume, WiFi e energia);
    - **Dock Flutuante Centralizado** com ícones vetoriais/nítidos, indicadores de container ativo/pausado e pré-visualização rápida;
    - **Busca Unificada (*CapySearch* / Spotlight)** integrada ao `CapyAI` para abrir apps, arquivos e comandos instantaneamente;
    - **Visão de Janelas & Espaços de Trabalho (*Mission Control*):** alternância rápida, organização lado a lado e acesso ao **Monitor de Containers / Forçar Encerramento**;
    - **Temas Claro / Escuro com Vidro Fosco** + chave de acessibilidade *"Reduzir Transparência / Modo Desempenho Máximo"* para hardware mais antigo.

### Critérios de aceite (validados localmente em `2026-12-14` — [Evidência consolidada](../../operations/etapa15-capydisplay2-aguas-do-brasil-20261214.md))

- [x] Compositor renderiza efeitos completos (vidro fosco, sombras, cantos arredondados, transparência e animações de janela) mantendo frame pacing estável em 60 FPS dentro do orçamento do `Tier 1` (`paint_max_us = 10112` em QEMU `virtio-2d`, `8723` em QEMU `gop-fb` e `8680` em VMware `gop-fb`, `dropped = 0`, `avx2 = 0`).
- [x] Modo *reduce-transparency* e fallback SSE2 em múltiplos núcleos preservam layout e responsividade idênticos quando GPU dedicada não estiver presente (`smp_tiles = 141` no QEMU `virtio-2d` e `84` no QEMU/VMware `gop-fb`).
- [x] Barra global, Central de Controle, Dock, Busca Unificada (`CapySearch`) e Espaços em `CapyUI` operam sobre display-list/camadas versionadas (`capy-compositor-v2`), com regressão de 10 apps + anti-travamento aprovada em QEMU e VMware (`paint = 10268 us`, `force-kill = 37–39 us`).

### Gates externos recomendados

- `make test-compositor-v2-effects` (testes determinísticos de blending, SDF rounded-rect, backdrop blur e invariantes de damage rect em host).
- `make smoke-x64-qemu-virtio-gpu-effects` (exercita scanout/flush VirtIO-GPU com efeitos de camadas ativos).
- `make smoke-x64-vmware-compositor-60fps` (valida sessões `CapyUI` com menu global, dock, Central de Controle e animações de abertura/fechamento em VMware Workstation).

---

## 19. Etapa 16 — Ecossistema Nativo Autônomo: `CapyLang` Runtime, SDK Nativo v1 e Maximização de Hardware

**Objetivo:** consolidar o ambiente nativo próprio de desenvolvimento e execução de aplicações no CapyOS — integrando `CapyLang`, `CapyBenchmark` e o **SDK Nativo v1** sobre containers (Etapa 14) e `CapyDisplay 2.0` (Etapa 15) — e extrair o máximo de vazão real de disco, rede e áudio do hardware.

**ROI:** alto — fecha o ciclo autônomo do sistema operacional: desenvolvedores e todos os módulos do ecossistema passam a construir aplicativos nativos rápidos, seguros e portáveis sem depender de nenhuma toolchain ou libc Linux externa.

### Entregáveis

- **`CapyLang` Integrado por Contrato (`capy-lang-host` v1 em Container Nativo):**
  - Loader de bytecode `.capyscript`/binário com verificação de versão e SHA-256 em Ring-3, executando estritamente dentro de um container `Tier 2` (Etapa 14).
  - Bindings nativos seguros para VFS (capabilities), configuração, rede TLS, áudio e **superfícies/camadas do `CapyDisplay 2.0`** (Etapa 15).
  - Apps benchmark interativos e determinísticos (`Snake`, `Asteroids`, demo interativa de UI/vidro fosco) medindo FPS, latência de input, uso de CPU e alocação de RAM via **`CapyBenchmark` (`capy-benchmark-report` v1)**.
- **SDK Nativo v1 (`sdk-capyos-v1` via `capypkg`):**
  - Cabeçalhos estáveis, `libcapyos` estática/modular cobrindo threads, containers/capabilities, eventos assíncronos, `CapyDisplay 2.0`, TLS, `CapyCodecs` e áudio.
  - CLI unificada para compilar, empacotar (`.bin` + `.manifest` assinado), instalar e perfilar aplicativos nativos CapyOS.
- **Maximização de Performance de Hardware no Core:**
  - **Storage:** múltiplas filas de submissão/conclusão no driver NVMe (`multi-queue` por núcleo SMP) e NCQ otimizado no AHCI + *read-ahead* adaptativo no `CapyFS v3`.
  - **Rede & TLS:** escalonamento de janela TCP, cópia zero/reduzida no caminho RX/TX das placas (`E1000`, `VirtIO-Net`, `RTL8821CE`, `NetVSC`) e cache/retomada de sessão TLS no BearSSL userland.
  - **Áudio:** ring-buffer DMA de baixa latência no driver HDA/USB sem *dropouts* sob carga gráfica simultânea.

### Critérios de aceite

- [x] Aplicações nativas em C e em `CapyLang` (`Snake`, `Asteroids` e apps `CapyUI`) rodam dentro de containers isolados com métricas determinísticas reportadas pelo `CapyBenchmark`.
- [x] Erro ou loop infinito em script/app nativa é contido pelo container/VM sem afetar o desktop nem outros processos.
- [x] SDK Nativo v1 gera e executa pacotes `capypkg` nativos ponta a ponta sem nenhum header, compilador ou biblioteca Linux no alvo.

> **Status Etapa 16 (2026-12-15):** **CONCLUÍDA** — validada em host (`test-sdk-native-v1`, `test-capylang-host-v1`, `test`, `audio-selftest`, `layout-audit`, `version-audit`), QEMU/KVM e VMware Workstation (`smoke-x64-vmware-capylang-container`, `smoke-x64-vmware-capylang-bench-games`, `smoke-x64-vmware-antifreeze-container`, `smoke-x64-vmware-compositor-60fps`). Ver [evidência completa](../../operations/etapa16-native-ecosystem-sdk-perf-20261215.md).

### Gates externos recomendados

- `make test-sdk-native-v1` (compila e valida app de amostra via SDK nativo + empacotamento `capypkg`).
- `make smoke-x64-vmware-capylang-container` (execução sandboxed com bindings de VFS/UI/áudio e contenção de erro).
- `make smoke-x64-vmware-capylang-bench-games` (`Snake` e `Asteroids` medindo FPS, latência e throughput com baseline `CapyBenchmark`).

---

## 19B. Etapa 16B — Navegador Web Autônomo 1.0 & Remoção de Tetos Monolíticos

**Objetivo:** entregar um navegador web nativo 100% autônomo, genérico, seguro e produtivo para uso diário até o **CapyOS 1.0**, eliminando qualquer hack específico de site e removendo todas as restrições artificiais de tamanho monolítico (`capyos64.bin <= 8 MiB`, `efiboot.img 16 MiB`, `VMM_LOW_KERNEL_CLONE_BASE = 0x04000000`, tetos de `8 MiB` em OTA/`capypkg`/HTTP).

**ROI:** máximo — transforma o `CapyBrowser` + `CapyCodecs` + host `capybrowser.elf` em uma plataforma web completa capaz de renderizar buscadores com imagens, plataformas de vídeo com streaming real, SPAs modernos, autenticação segura com cookies/OAuth e suítes Office online sem acoplamento externo.

### Princípios Invioláveis da Etapa 16B

1. **Separação Limpa entre Primitivas de SO e Motor Web Genérico:**
   - **`CapyOS`** fornece exclusivamente primitivas genéricas de sistema operacional: isolamento por container `capy-container-v1` (uma aba/origem por container), VMM/PMM/`capy_mmap`, VFS/`CapyFS v3` cifrado, pilha TCP/UDP/DNS/TLS/HTTP, compositor `CapyDisplay 2.0` + janela/input/clipboard/IME UTF-8, ring-buffer de áudio PCM e carregamento de processos ELF em disco.
   - **`CapyBrowser` + `CapyCodecs`** implementam exclusivamente padrões web genéricos (HTML5, CSS3, Display List, ES6+/TS-compat JS, Web APIs, mídia progressiva/fragmentada, formulários, downloads, política de sessão/privacidade).
   - **Zero Lógica Específica de Site:** é estritamente proibido manter arquivos, símbolos, User-Agents de aplicativo móvel, URL unwrappers, sintetizadores HTML ou desvios por domínio (YouTube, Google `gbv=1`, storyboards proprietários etc.) no kernel, userland ou `CapyBrowser`.
2. **Integridade Anti-Bot / Segurança:** nunca burlar CAPTCHAs ou desafios anti-bot e nunca personificar clientes privados de aplicativos móveis (Android/iOS).
3. **Referência Técnica Externa sem Acoplamento:** Mozilla Firefox (`/home/henrique/src/firefox-ref`, checkout esparso somente leitura fora do workspace) serve exclusivamente como referência arquitetural e oráculo de testes/paridade. **Zero** dependência em runtime de Linux, macOS ou Windows (`CapyLX`, Wayland, Mesa, Win32) até o `CapyOS 1.0`.

### Remoção dos Tetos Monolíticos & Entrega em Disco (`CapyFS v3` Cifrado)

- **Entrega em Dois Estágios no `CapyFS v3` Cifrado:** retirar binários de aplicações grandes e pacotes de fontes/mídia de `embedded_progs.c` / `browser_font_blob.S`, mantendo apenas utilitários mínimos de recuperação no kernel e provisionando `/system/bin/capybrowser.elf`, `/system/share/fonts/noto_sans.bin` e assets de sistema com verificação SHA-256 no volume `DATA` cifrado (e atualizações incrementais via `capypkg`).
- **Carga Streaming de ELFs em Disco (`elf_load_from_vfs_file`):** ler cabeçalhos `Elf64_Ehdr`/`Elf64_Phdr` e transmitir segmentos `PT_LOAD` em blocos de `4 KiB`/`64 KiB` direto para páginas físicas de usuário (`O(1)` de `kheap`, sem teto de `16 MiB` em `kmalloc`), habilitando `sys_exec_fp` e shell para executar ELFs do VFS dentro de containers `capy-container-v1`.
- **Expansão do Espaço de Usuário & Arenas `capy_mmap`:** elevar `VMM_LOW_KERNEL_CLONE_BASE` de `0x04000000` (`64 MiB`) para `0x10000000` (`256 MiB`) com split preguiçoso (*lazy PD splitting*) em `vmm_map_page()`, substituir buffers `.bss` gigantes por arenas `capy_mmap` paginadas sob demanda em `VMM_USER_MMAP_BASE` e dimensionar cotas de container (`> 192 MiB` RAM, `max_fds >= 128`) e VMs de teste (`>= 2048 MiB` RAM).
- **Eliminação dos Tetos Artificiais de `8–16 MiB`:** parametrizar `efiboot.img`, tornar `uefi_load_selected_slot()`, `storage_runtime.c` e `update_agent` baseados em streaming incremental com SHA-256 por setor/chunk sem buffer monolítico em RAM, e levantar os tetos artificiais de `8 MiB` em `update_agent.h`, `capypkg.h`, `http.h` e `CapyBrowser/tools/release_gate.py` — permitindo que o sistema escale em disco até a casa de GiB com boot, memória e execução limpos e rápidos.

### Requisitos Completos do Navegador 1.0 Produtivo

- **HTML5 & CSS3 (`CapyBrowser`):** tree builder HTML5 completo (tags implícitas, recuperação de formatação, `<svg>`, `<canvas>`, `<video>`, `<audio>`, `<iframe>`, `<textarea>`, `<select>`, `[contenteditable]`, decodificação UTF-8), seletores e combinadores completos (` `, `>`, `+`, `~`, atributos, pseudo-classes `:hover`/`:focus`/`:active`/`:nth-child()`/`:not()`/`:checked`/`:disabled`), `@media`, `@font-face`, CSS variables `var(--x, fallback)`, `calc()`/`min()`/`max()`/`clamp()`, unidades `rem`/`em`/`%`/`vw`/`vh`/`px`, `inline`/baseline/wrapping, **Flexbox**, **Grid**, `table`, `position: relative/absolute/fixed/sticky`, `z-index`, `overflow`, `transform`, `box-shadow`, gradientes, `opacity`, `border-radius` e display-list `CAPY_DL_PX` com clip/scroll/SVG/estilos de fonte/cursores/seleção.
- **`CapyJS 2.0` (ES6+/TS-compat) & Web APIs (`CapyBrowser`):** escopo léxico/closures, `class`/`extends`/`super`, `Symbol`/iteradores/`for..of`, geradores, `Proxy`/`Reflect`, `WeakMap`/`WeakSet`, `ArrayBuffer`/`TypedArray`/`DataView`, `TextEncoder`/`TextDecoder`, `URL`/`URLSearchParams`, `Promise`/`async`/`await`, eventos capture/target/bubble + `KeyboardEvent`/`MouseEvent`/`InputEvent`/`FocusEvent`/`ClipboardEvent`, `MutationObserver`/`ResizeObserver`/`IntersectionObserver`, `getBoundingClientRect()`, `getComputedStyle()`, `innerHTML`/`outerHTML`/`insertAdjacentHTML`, `Range`/`Selection`, `contentEditable`, `navigator.clipboard`, `fetch()`/`Request`/`Response`/`Headers`/`AbortController`/CORS, `FormData`, `XMLHttpRequest`, `WebSocket` hook, `requestAnimationFrame` e `CanvasRenderingContext2D` completo.
- **Mídia em Streaming (`CapyCodecs` + `CapyOS`):** demuxing incremental e por `Range`/fMP4/WebM (`H.264`, `VP8`, `VP9`, `AAC`, `Opus`, `Vorbis`), animações `SVG`/`WebP`/`AVIF`/`APNG`/`GIF`, aceleração SSE2 (`avx2=0` compatível) e reprodução de áudio via **ring-buffer PCM em streaming** (`SYS_AUDIO_PCM_PLAY`/`SYS_AUDIO_STATUS`) sem limite de `2 MiB` / `11 s`.
- **Rede, Autenticação, Sessões & Edição Produtiva (`CapyOS` + `CapyUI`):** pool HTTP/1.1 keep-alive, chunked + `gzip`/`deflate`, métodos `OPTIONS`/`PATCH`/`PUT`/`DELETE`, cookie jar RFC 6265 persistente e cifrado no `CapyFS v3` (`SameSite`, `Secure`, `HttpOnly`), CORS preflight, BearSSL TLS com suites modernas/ALPN/resumption + fluxos OAuth2/login persistente, clipboard do sistema (`SYS_CLIPBOARD_GET/SET`), input UTF-8/dead-keys/IME PT-BR/EN/ES, cursores dinâmicos e resize repassados a janelas ring-3.

### Critérios de aceite da Etapa 16B

- [ ] Zero símbolos/arquivos/UAs/desvios site-specific em `CapyOS` e `CapyBrowser`; estrito cumprimento de `<= 900` LOC por `.c` em `CapyOS`, `CapyBrowser` e `CapyCodecs`.
- [ ] `capyos64.bin` enxuto com `/system/bin/capybrowser.elf` e `/system/share/fonts/noto_sans.bin` carregados do `CapyFS v3` cifrado em containers `capy-container-v1`; carga ELF > 20 MiB, `vmm_map_page` > `0x04000000` e `capy_mmap` validados.
- [ ] Paridade visual e funcional (`compare_firefox_capy.py` em VM `>= 2048 MiB` RAM + VMware + UEFI + E1000) aprovada no Acid Web Test, Google (com imagens), Bing, YouTube & outros sites de vídeo (layout + vídeo/áudio em streaming > 11 s), Facebook, fluxo OAuth/cookies/CORS persistente e fluxo de edição rica estilo Office online (`contentEditable`, Range/Selection, clipboard, Canvas 2D, SVG).

### Checkpoint de Estabilização Pré-Commit (2026-12-21)

Antes do próximo commit coordenado, foram corrigidos e verificados (sem stage/commit) 7 defeitos de estabilidade e UX:

1. **CapyAI (execução garantida):** `capyai_model_route.c` retorna `0` quando `capyai_fg_infer()` falha, permitindo fallback transparente para o planner nativo `capy-ai-core` (`capyai_plan()`). Validado em host (`test_capyai_model_route`), CLI (`capyai listar arquivos`) e app gráfico (print `docs/screenshots/CapyUI/aguas-2.0/capyai-action.png`).
2. **Rede / DHCP / TCP:** serialização `g_poll_busy` e `g_dhcp_busy` em `stack.c`, preservação do ARP em renovação idêntica, fallback `siaddr` quando opção 54 falta, `net-mode dhcp` com timeout de `6000 ms`, drenagem periódica RX (`E1000` descartando `desc->errors`) e GC de conexões `FIN_WAIT_1`/`FIN_WAIT_2`/`CLOSING`/`LAST_ACK`/`TIME_WAIT` em `tcp_timer_tick()` chamado por `networkd`. Validado em host (`test_net_dhcp_wire`, `test_tcp_throughput`) e QEMU (`terminal-dhcp.png`: lease `10.0.2.15`, `drop=0`).
3. **Desligamento ACPI / SMP / VMware:** `acpi_shutdown()`/`acpi_reboot()` executam `cli` + `smp_halt_other_cpus()` (INIT IPI nos APs), `parse_s5_from_dsdt()` lê `SLP_TYPa` e `SLP_TYPb`, aguarda transição S5 e evita portas `0x604`/`0xB004` em VMware (`CPUID 0x40000000`). Validado em QEMU (`shutdown-off` -> `rc=0`) e boot descartável VMware 2 GiB/4 vCPUs (`7.59 s`, `0` falhas em `vmware.log`; S5 interativo via UI no VMware permanece pendente).
4. **Menu de contexto Águas do Brasil:** `context_menu.c` estilizado com cantos `r=12`, largura `204 px`, ícones vetoriais, `Noto Sans` e realce claro/escuro (preservando caminho clássico nos testes legados). Validado em `test_overlay_damage` e `context-menu-aguas.png`.
5. **Áudio sob múltiplos apps:** buffer IRQ dedicado em `audio_service.c`, fast-path `g_active_astreams` em `audio_stream_client.c`, publicação de snapshot condicionada a progresso/refill, tolerância a até 3 falhas transitórias consecutivas de `refill_fragment` e `quantum_ticks=4` para `audio-pump`. Validado em `test_audio_low_latency` e captura `hda.wav` QEMU (`352341` frames, `48 kHz`, `peak=13301`).
6. **Resize sem tela escura:** `compositor_resize_window()` preserva os pixels sobrepostos da superfície anterior e `CAPY_GFX_EV_RESIZE` em `browser_app_input.c` realiza reflow sem re-parsear/re-baixar/re-executar scripts nem derrubar o app em erros transitórios. Validado em `test_compositor_events` e `browser-resize-loading.png` / `browser-resize-loaded.png`.
7. **Dock hover contínuo:** `DOCK_GAP` `8 → 12`, `DOCK_DIVIDER_GAP` `12 → 16`, `DOCK_PAD_X` `16 → 18`, `radius` `116 → 140` e `dock_hover_slot_at()` escolhendo o ícone mais próximo dentro da barra (zero snap-back nos vãos). Validado em `CapyUI validate` e `dock-hover-gap.png`.

---

## 19C. Etapa 16C — Desacoplamento Total, Autonomia de Repositórios, Remoção de Código Legado e Reconciliação Pré-1.0

**Objetivo:** garantir que o **CapyOS 1.0** seja entregue **sem código legado ativo, tombstones, stubs incompletos ou sujeira estrutural**, com todos os **8 repositórios totalmente desacoplados e autônomos** para desenvolvimento e validação isolados, zero contradições de segurança/contrato/build e desempenho/segurança comprovados ponta a ponta.

**ROI:** máximo para manutenibilidade, segurança e escala de longo prazo — permite que qualquer desenvolvedor ou agente de IA clone um único repositório e trabalhe com segurança, velocidade e autonomia completa sem depender do restante do workspace.

### Pilar A — Remoção Completa de Código Legado, Tombstones, Quarentenas e Sujeira

- **Eliminar tombstones migrados e falsos fallbacks:** remover os stubs `MIGRATED:` sem código em `CapyOS/src/apps/`, `CapyOS/src/gui/desktop/` e `CapyOS/src/gui/window/` e eliminar afirmações obsoletas de "fallback compilável in-tree" no `CapyOS/Makefile` e em `docs/` (`PROFILE=core-only` passa a ser o único build sem desktop; `PROFILE=full` consome contrato versionado do `CapyUI`).
- **Remover legado 32-bit e utilitários obsoletos:** excluir `CapyOS/src/core/kernel.c`, `CapyOS/src/core/kcon.c` e `CapyOS/tools/host/gen_grub_cfg`, consolidando o único módulo ativo (`src/core/work_queue.c`) em localização coerente.
- **Extrair quarentenas fora da base 1.0:** remover ou extrair `CapyOS/src/kernel/linux_compat/`, `CapyOS/tests/kernel/linux_compat/` e `CapyOS/userland/lib/musl/` do repositório principal do `CapyOS 1.0` para o horizonte opcional pós-1.0 (`CapyLX`, §21), garantindo zero tabelas de ABI Linux no núcleo 1.0.
- **Limpar código/comentários/resíduos mortos:** remover fallback/comentário obsoleto `0x04000000` em `CapyOS/src/memory/vmm.c`, comentários defasados em `src/services/update_agent_transact.c` ("unsupported"), `include/net/http_cookies.h` ("SameSite ignored"), `include/gui/desktop_runtime.h` ("embedded blob") e `src/services/capypkg/capypkg_install.c` ("8 MiB"); remover caminho absoluto hardcoded em `CapyOS/Automation/read_serial.sh`; remover snapshot BMP depreciado `CapyBrowser/src/codecs/` (aposentando/migrando `tests/test_browser_codecs.c`); adicionar `build-cmake/` em `CapyBrowser/.gitignore`; eliminar o único `#include <string.h>` legado em `CapyCodecs/src/image/ico_decode.c`; remover diretório vazio `CapyAI/capystate/` e arquivos `.su` residuais na raiz do workspace.
- **Fechar ponto cego de auditoria:** estender `CapyOS/tools/scripts/audit_source_layout.py --strict` para auditar também `userland/` e `sdk/` (teto `<= 900` LOC e fronteiras `internal/`).

### Pilar B — Desacoplamento Total e Autonomia Isolada de Desenvolvimento & Validação (8/8 Repositórios)

- **`CapyUI` ↔ `CapyOS` (encerrar exceção ADR-0007 Opção A antes do 1.0):** definir ABI versionada de host-adapter (`capy-ui-desktop-session` v2) com headers e harness mock locais dentro do `CapyUI`, eliminando os 16 namespaces de `#include` diretos de `CapyOS/include` em `CapyUI/src/{desktop,window,apps}` e removendo a necessidade de espelhar manualmente `.o` (`DESKTOP_OBJS`, `WINDOW_OBJS`, `APPS_OBJS`) em `CapyOS/Makefile`. Endurecer `CapyUI/Makefile` `check-decoupling` (capturando `"..."` e namespaces como `audio/` e `branding/`), corrigir ordenação de tags em `CapyUI/tools/abi_guard.sh` entre pré-1.0 e 1.0, e validar localmente **todos** os caminhos protegidos por `#ifdef` (`CAPYUI_WIDGET`, `CAPYAI`, smokes) em checkout isolado.
- **`CapyLang` (propriedade única da VM e bindings reais):** resolver a cisão em que `CapyLang` é somente Rust enquanto a VM C11 freestanding reside em `CapyOS/userland/lib/capylang-vm/` — ou mover a VM C11 canônica + `sources.mk` + testes host para `CapyLang` (consumida via contrato versionado) ou publicar suíte autoritativa de conformidade/KAT `bytecode-v0` executada de forma independente na CI de ambos os repositórios. Substituir stubs de contador/em memória (`gfx2d::*`, `fs::*`, `config::*`) por bindings sandboxed reais e exportar `E_INVALID_ASSIGN_TARGET`/`E_METHOD_ARITY` em `CapyLang/crates/capy-emitter/src/lib.rs`.
- **`CapyBenchmark` ↔ `CapyOS/sdk`:** unificar ou alinhar formalmente `CapyBenchmark` (`capy-benchmark-report` v1) com `CapyOS/sdk/include/capyos/benchmark.h` (`sdk/src/capyos_bench.c`), eliminando formatos incompatíveis duplicados, e corrigir a contradição `uint32_t seed` vs `64-bit`.
- **`CapyBrowser` (isolamento limpo das 3 camadas e empacotamento):** manter `src/` 100% freestanding e validável isoladamente; alinhar alvos `all:` e `.PHONY:` no `Makefile`; validar todas as chaves ABI do manifesto em `tools/release_gate.py`; impedir que arquivos não rastreados em `docs/` contaminem hashes determinísticos de `capypkg` (`src docs VERSION`); e manter o shell opcional (`app/` + `platform/`) com lint/ASan/CI explicitamente separados sem contradizer a garantia de zero deps de SO de `src/`.
- **`CapyCodecs` (fronteiras internas limpas):** eliminar o acoplamento cruzado `src/audio/aac_decode.c -> ../video/internal/mp4_demux.h` (extraindo seam compartilhado de demux MP4), resolver a divisão de GIF animado (`capy_image_anim_decode_frame` em `src/image/detect.c` vs `src/video/video_containers.c`), criar alvo `capypkg` de vídeo (`org.capyos.codecs.video-core`) e corrigir caminhos antigos em `THIRD_PARTY_NOTICES.md` (`src/*/internal/`).
- **`CapyAI` (validação isolada e empacotamento completo):** corrigir `tests/functiongemma_encoder_harness.c` (`artifacts/functiongemma/selector-ptbr/` → `capyai/data/selector-full-v2/`), incluir `capyai/data/selector-full-v2/*` onde requerido em `pyproject.toml`/`MANIFEST.in`, criar `NOTICE` na raiz e documentar fluxo claro de `GEMMA-TERMS.txt`, além de incluir compilação/sanitização C11 (`host` e `-DCAPY_FG_FREESTANDING_X64`) para `src/core/capy_functiongemma*.c` e `experiments/functiongemma/test_lab.py` na validação/CI do próprio `CapyAI`.
- **Contrato de Desenvolvedor Autônomo (8/8 repositórios):** clonar **qualquer** repositório isoladamente deve prover contexto completo (`AGENTS.md` hierárquico + `README.md`, `docs/compatibility.md` e `SECURITY.md` alinhados), build/lint/compilação endurecida (`security`)/ASan+UBSan/testes unitários, de contrato e negativos/empacotamento reproduzível usando apenas mocks locais, `.gitattributes` impondo LF e stripping seguro de `\r\n` em `CAPY_PKG_VERSION` (`CapyCodecs/Makefile`, `CapyBenchmark/Makefile`).

### Pilar C — Fechamento de Lacunas de Segurança, Contratos Quebrados e Recursos Incompletos

- **Primeiro boot fail-closed (`Ed25519` obrigatório):** remover `profile.repo_signed = 0` e o repositório `"modules"` não assinado apontando para a URL oficial em `CapyOS/src/config/first_boot/modules.c`; exigir `require_signature=1` validado contra `CAPYPKG_PUBLISHER_PUBLIC_KEY_BYTES` já no primeiro boot 1.0.
- **Limites de streaming unificados (zero gargalos `8 MiB`):** eliminar/elevar os tetos residuais `HTTP_MAX_RESPONSE_SIZE` (`CapyOS/include/net/http.h`) e `CAPY_MANIFEST_PAYLOAD_MAX` (`CapyAgent/src/component_index/component_manifest.h`), migrar `src/services/capypkg/capypkg_install.c` para o caminho streaming `O(1)` (`src/services/pkg_stream_install.c`) e ativar detecção real de ciclos via `capy_component_plan_*` em `CapyAgent/src/component_index/publish_resolver.c`.
- **Alinhamento do SDK nativo:** unificar `CAPYOS_SDK_VERSION` (`sdk/include/capyos/abi.h`) com `sdk_version` (`tools/sdk/capyos_sdk.py`) e alinhar as chaves de manifesto emitidas por `capyos-sdk package` (`name=`, `payload_url=`, `payload_sha256=`, `payload_size=`) ao parser `capypkg_manifest.c`.
- **Completude e segurança de codecs:** resolver a divergência de Profiles 1/2 sob `-DCAPYOS_HAVE_CAPYCODECS_VP9` entre `video_caps.c` e `tests/video/test_vp9_inter.c`, ativar `-DCAPYOS_HAVE_CAPYCODECS_VP9`, `-DCAPY_AUDIO_ENABLE_FLAC`, ASan/UBSan, `make package` e oráculos Vorbis no `Makefile`/CI do `CapyCodecs`; ativar verificação CRC-32 de chunks em `png_decode.c`; concluir o escopo Opus 1.0 (SILK+Hybrid+CELT completo ou contrato explicitamente fechado) e conectá-lo de forma limpa ao userland.
- **Contratos do navegador:** unificar política de `User-Agent` (`CapyBrowser/src/session/session.c` vs `capy_js2_dom.c` vs `platform/`) e alinhar `browser-core-integration-contract.md` ao mecanismo real de clipboard/IME via `SYS_WINDOW_POLL_EVENT` (`CAPY_GFX_EV_*`, removendo referências a `SYS_CLIPBOARD_GET/SET` inexistentes ou implementando syscalls consistentes).
- **Endurecimento de supply-chain CI (8/8 repositórios):** fixar `actions/cache` em SHA de 40 caracteres em `CapyLang/.github/workflows/rust.yml`, auditar `persist-credentials: false` em `CapyOS`/`CapyAI`/`CapyUI` e sincronizar `CapyOS/tools/scripts/modules_index_catalog.py` com `release_siblings.env`.

### Pilar D — Reconciliação Integral de Documentação, Versões e Contexto

- Sincronizar `STATUS.md`, `README.md`, `SECURITY.md`, `CONTRIBUTING.md`, `docs/compatibility.md`, `docs/reference/integration/`, `CapyUI/src/apps/software_center.c`, `CapyAI/docs/governed-orchestrator.md` (8 ferramentas), e `governance/{ECOSYSTEM_MAP,QUALITY_GATES,VERSION_CURATION,COMPATIBILITY_MATRIX}.md` com os manifestos canônicos (`VERSION`, `VERSION.yaml`, headers como `SYSCALL_COUNT`, `VMM_LOW_KERNEL_CLONE_BASE`, `PROCESS_FD_MAX`, `TASK_MAX_COUNT`), mantendo os `44` arquivos `AGENTS.md` coerentes após cada mudança estrutural.

### Pilar E — Performance, Isolamento e Segurança Verificados por Repositório

- Zero vazamentos/UB sob ASan/UBSan em todos os repositórios C; `make rust-validate` (`clippy -D warnings`) verde em `CapyLang`; `make mass-eval-check` (zero leakage e zero underclassification de risco) verde em `CapyAI`; `<= 900` LOC em 100% do código C/header auditado (incluindo `userland/` e `sdk/`); otimizações SSE2 medidas e `avx2=0`-compatíveis; pacotes `capypkg` reproduzíveis em dois passos em todos os produtores; zero regressão nos pisos anti-travamento (`Tier 1 < 16 ms`, Force-Quit `< 100 ms`).

### Critérios de aceite da Etapa 16C

- [ ] Zero tombstones `MIGRATED:`, legado 32-bit, quarentenas Linux/musl, snapshots depreciados ou resíduos `.su`/diretórios vazios no escopo 1.0; `audit_source_layout.py --strict` cobrindo `src/`, `include/`, `tests/`, `tools/`, `userland/` e `sdk/` com `0` warnings.
- [ ] **8/8 repositórios** passam build, `lint`, `security`, sanitizadores/testes e `make package` reproduzível em **checkout isolado** (sem diretórios irmãos presentes).
- [ ] `CapyUI` desacoplado de `CapyOS/include` via `capy-ui-desktop-session` v2; `CapyLang` com propriedade/conformidade de VM unificada e bindings reais; `CapyBenchmark` alinhado ao SDK; `CapyCodecs` sem acoplamento `audio -> video` e com VP9/FLAC/Opus/CRC consistentes; `CapyAI` validando `capy_functiongemma*.c` e empacotando `selector-full-v2` + `NOTICE`.
- [ ] Primeiro boot `CapyOS` estritamente fail-closed (`require_signature=1`); streaming unificado sem teto `8 MiB` em `HTTP`/`capypkg`/`CapyAgent`; SDK com versão e schema de manifesto alinhados; CI 8/8 com SHA pins e `persist-credentials: false`.
- [ ] Documentação canônica, matrizes e `AGENTS.md` 100% reconciliados sem conflitos código-vs-doc abertos.

### Gates obrigatórios

- Execução isolada (sem siblings no caminho) de `make validate` / `make rust-validate` / `make release-check` / `make package` (em 2 passes) em cada um dos 8 repositórios.
- `python3 CapyOS/tools/scripts/audit_source_layout.py --repo CapyOS --strict` (com `userland/` e `sdk/` incluídos), `audit_version_manifest.py` e `governance/validators/validate_governance.py`.
- Regressão integrada `CapyOS` (`make release-check TOOLCHAIN64=elf`, smokes QEMU e VMware confirmando `first_boot` assinado, streaming > 8 MiB, `CapyUI` v2, `CapyLang` bindings reais e baselines `CapyBenchmark`).

---

## 20. Etapa 17 — Plataforma 1.0 Hardening, Segurança Total e Certificação de Hardware

**Objetivo:** consolidar o CapyOS como sistema operacional nativo, autônomo, seguro e auditável pronto para lançamento **1.0** em uso contínuo e multi-plataforma.

**ROI:** máximo para produção — transforma toda a base construída em produto sólido, certificando segurança criptográfica, resistência a falhas, desempenho sob estresse prolongado e compatibilidade em hardware real.

### Entregáveis

- **Segurança & Defesa em Profundidade:**
  - **UEFI Secure Boot + Measured Boot** validando bootloader, kernel e manifesto antes do handoff.
  - **Firewall com estado (*stateful*) por container:** controle explícito de portas/endereços/protocolos por aplicativo `Tier 2` e por rede/WiFi confiável ou pública.
  - Auditoria integral do conjunto criptográfico e de isolamento: `Argon2id` + `AES-XTS` em disco, integridade Merkle `CapyFS v3`, assinaturas `Ed25519` em updates A/B e `capypkg`, isolamento por origem e container no `CapyBrowser`, *fuzzing* contínuo de parsers e syscalls.
- **Suíte Nativa 1.0 e Experiência Polida:**
  - **Central de Software & Atualizações** usando o pool de downloads paralelo (Etapa 13) com histórico visual, progresso por pacote e rollback seguro.
  - **Monitor de Sistema & Containers** em tempo real exibindo uso de CPU por núcleo SMP, consumo por Tier (`Core`, `Desktop`, cada `App Container`), rede/disco/bateria e botão de Forçar Encerramento garantido.
  - Suite completa nativa polida (`File Manager`, `Terminal`, `Editor`, `Music/Media`, `Browser`, `CapyAI`, `Ajustes`).
- **Certificação Multi-Plataforma & Baseline Regressiva `CapyBenchmark`:**
  - Plataforma primária certificada: **VMware Workstation + UEFI + NVMe/E1000**.
  - Compatibilidade oficial certificada: **Hyper-V Geração 2 (`VMBus`, `StorVSC`, `NetVSC`, `SynthHID`)** com todos os gates verdes sem regredir VMware.
  - Certificação em **Hardware Físico de Referência** (`ASUS H510M-E`, Intel CPU, `I219-V`, GPU/UEFI GOP scanout, `NVMe`, `USB HID`, áudio HDA/USB e placa WiFi RTL8821CE / bateria ACPI em notebook de teste).
  - Baseline regressiva congelada no `CapyBenchmark` cobrindo tempo de boot, latência anti-travamento sob estresse, 60 FPS no `CapyDisplay 2.0`, throughput do instalador paralelo e *soak test* prolongado.

### Critérios de aceite

- [ ] Etapa 16C fechada: zero código legado/tombstones/quarentenas/incompletudes no escopo 1.0, 8/8 repositórios validados em checkout isolado com CI endurecida (SHA pins e `persist-credentials: false`) e zero divergências de contrato ou documentação abertas.
- [ ] Auditoria completa de segurança (Secure Boot, firewall por container, `release-check`, CodeQL/sanitizadores e fuzzing de fronteira) verde sem achados críticos ou médios abertos.
- [ ] Gates VMware, Hyper-V Gen2 e checklist de hardware físico aprovados integralmente com evidência reproduzível.
- [ ] Nenhum bloqueador de performance nos baselines do `CapyBenchmark` (`boot`, `60 FPS`, `latência Tier 1 < 16 ms sob carga`, `reclaim < 100 ms`).

### Gates externos recomendados

- `make release-check` em pipeline CI oficial.
- `make smoke-x64-vmware-1.0-soak` (carga prolongada combinando browser, mídia, downloads paralelos, áudio e múltiplos containers).
- `make smoke-x64-vmware-firewall-block` (valida bloqueio por container e isolamento de rede).
- `make smoke-x64-hyperv-boot` e `make smoke-x64-hyperv-input-storage-net`.
- `make smoke-x64-vmware-capylang-benchmark-regression`.

---

## 21. Horizonte Pós-1.0 — Camadas Opcionais de Tradução em Userland (`CapyLX` & `CapyWX`)

**Princípio inviolável:** após a entrega estável e autônoma do **CapyOS 1.0**, caso o usuário queira executar aplicativos de outros ecossistemas (ferramentas CLI/GUI Linux, aplicações Windows `.exe`, ou ports futuros de navegadores pesados como Firefox/Chromium), isso será oferecido **exclusivamente como pacotes opcionais instaláveis em espaço de usuário via `capypkg`**, nunca como parte do kernel nem do sistema base:

- **Primitiva Única e Agnóstica no Núcleo:** um pequeno mecanismo de *Userland ABI/Syscall Dispatch* (`~50` linhas) que apenas encaminha syscalls não-nativas de um processo marcado para seu próprio tradutor em Ring-3, **sem conter tabelas Linux ou Windows no kernel**.
- **`org.capyos.compat.linux` (`CapyLX` — Pós-1.0, opcional):** loader ELF64 + tradutor Linux→CapyOS em espaço de usuário rodando dentro de container `Tier 2` com prefixo isolado (`/var/compat/linux/...`) e ponte opcional de display sobre o `CapyDisplay 2.0`.
- **`org.capyos.compat.windows` (`CapyWX` — Pós-1.0, opcional):** loader PE64 + bibliotecas de tradução (`ntdll`, `kernel32`, `user32`, `gdi32` → API nativa CapyOS / `CapyDisplay 2.0`) em espaço de usuário dentro de container `Tier 2` e prefixo isolado (estilo Wine).
- **Autonomia preservada:** quem não instalar nenhum pacote de compatibilidade roda um sistema operacional 100% puro CapyOS, sem nenhuma linha de código Linux ou Windows carregada.

---

## 22. Módulos — etapas e critérios de desenvolvimento por módulo

Esta seção acompanha a **trilha de desenvolvimento de cada módulo desacoplado** do workspace, alinhada às Etapas 1–17 (§3). A fonte de verdade de versões e ABIs permanece em [`../../reference/integration/compatibility-matrix.md`](../../reference/integration/compatibility-matrix.md) e no [`VERSION.yaml`](../../../VERSION.yaml).

### 22.0 Critérios de desenvolvimento comuns (todos os módulos desacoplados)

Estes gates valem para **`CapyUI`, `CapyBrowser`, `CapyCodecs`, `CapyAgent`, `CapyAI`, `CapyLang` e `CapyBenchmark`**:

1. **Desacoplamento total** — `src/` do módulo nunca inclui headers do kernel do CapyOS nem depende de headers/ABIs Linux/Windows/macOS; serviços de plataforma entram por **callbacks de host adapter injetados**.
2. **Fail-closed + determinístico** — mesma entrada `(bytes, config, limites)` ⇒ mesma saída, mesma sequência de warnings e mesmo veredito; entrada malformada vira diagnóstico tipado recuperável.
3. **ABI aditiva dentro de uma major** — novos campos/códigos/tipos são permitidos; quebras exigem bump de major explícito.
4. **Ownership de memória injetado** — toda memória é fornecida/limitada pelo chamador (e respeita cotas do container a partir da Etapa 14).
5. **Limites declarados e host tests** — `make validate` + `make package` gerando artefatos `.bin` + `.manifest` válidos para `capypkg`.
6. **Governança cross-repo** — bump de versão + `docs/compatibility.md` + registro na matriz de compatibilidade antes de contar como progresso oficial.
7. **Autonomia isolada de desenvolvimento e validação (Etapa 16C)** — checkout isolado do repositório fornece todo o contexto (`AGENTS.md` hierárquico + mocks locais) para desenvolver, testar (unit/contrato/negativos/sanitizadores) e empacotar sem precisar de irmãos.
8. **Zero legado, código morto ou sujeira de empacotamento (Etapa 16C)** — sem tombstones, arquivos não compilados, resíduos depreciados ou problemas de CRLF/LF em `VERSION`/`Makefile`; `capypkg` determinístico e blindado contra arquivos não rastreados.
9. **Contexto `AGENTS.md` sincronizado** — atualizar apenas em mudanças de fronteira, contrato, invariante, fonte de verdade ou validação (sem changelogs e sem estado volátil).

### 22.1 `CapyOS` (core) — `0.16.1+20261221`

- **Papel:** núcleo autônomo (boot UEFI, drivers, SMP/QoS/containers, `CapyFS v3`, rede/TLS/HTTP/cookies/CORS, compositor `CapyDisplay 2.0`, input/clipboard/IME, áudio PCM ring-buffer, `capypkg`, segurança, carga streaming ELF, SDK nativo v1 e gates).
- **Trilha ativa:** **Etapas 1–16 entregues nas branches de integração** (**Etapa 15** validada com `CapyDisplay 2.0` e desktop `Águas do Brasil` em 60 FPS; **Etapa 16** validada com `CapyLang v0.2.0`, `CapyBenchmark v0.0.13`, SDK Nativo v1 e maximização de I/O). A certificação física da Etapa 11 (WiFi OTA e bateria física) continua pendente. **Etapa 16B** ativa, seguida pela **Etapa 16C** (remover tombstones `src/apps/` e `src/gui/{desktop,window}/`, legado `src/core/{kernel,kcon}.c` e `gen_grub_cfg`, extrair `linux_compat/` e `userland/lib/musl/`, cobrir `userland/` e `sdk/` no `audit_source_layout.py --strict`, impor `require_signature=1` no `first_boot/modules.c`, alinhar `HTTP_MAX_RESPONSE_SIZE` e `pkg_stream_install`, unificar versão/manifesto do `capyos-sdk` e sincronizar `modules_index_catalog.py`) antes da **Etapa 17**.
- **Invariantes permanentes:** zero dependência Linux/Windows/macOS no core; zero lógica específica de sites no SO; toda mutação crítica atômica/protegida; `audit_source_layout.py --strict` sem avisos (`<= 900` LOC por `.c`); binários pesados de userland (`/system/bin/capybrowser.elf`, fontes/assets) entregues no `CapyFS v3` cifrado sem tetos artificiais de `8 MiB` em `capyos64.bin`, OTA ou `capypkg` e sem teto `0x04000000` de address space.

### 22.2 `CapyUI` — `0.29.0-alpha` (ABIs `capy-ui-widget` v2.22 + `capy-ui-desktop-session` v1 → v2)

- **Papel:** shell desktop, window manager, tema e apps essenciais do usuário (`org.capyos.ui.widget-core` + `org.capyos.ui.desktop-session`).
- **Entregue:** tema clássico moderno, taskbar, launcher, desktop session, apps integrados, `TaskPlan v1` com `CapyAI`, indicador real de bateria ACPI no tray, marcação `Tier 1 (DESKTOP_INTERACTIVE)`, aba **Containers** no Gerenciador de Tarefas com banner de reserva Core/Desktop, fluxo de **Forçar Encerramento** (`Ctrl+Alt+Esc` / botão `Force`) e desktop `Águas do Brasil` sobre `capy-compositor-v2`.
- **Trilha autônoma (Etapas 15–17):**
  - **Central de Software:** integração da fila do desktop com o pool paralelo entregue na Etapa 13 e remoção de versão hardcoded em `software_center.c`.
  - **Etapa 16B+:** roteamento completo de eventos UTF-8 `KEY_DOWN` + modificadores, clipboard/IME/file-pick (contrato alinhado aos eventos aditivos em `SYS_WINDOW_POLL_EVENT`), cursores dinâmicos e resize para janelas ring-3 (`gfx_owner_pid != 0`).
  - **Etapa 16C:** encerrar exceção de acoplamento ADR-0007 Opção A via `capy-ui-desktop-session` v2 + mocks locais (zero `#include` direto de `CapyOS/include`, fim do espelhamento manual em `CapyOS/Makefile`), endurecer `check-decoupling` (aspas `""` + `audio/`/`branding/`), corrigir `abi_guard.sh` e cobrir todos os caminhos `#ifdef` localmente.

### 22.3 `CapyBrowser` — `0.8.2` (ABIs `capy-browser-core` v1 + `capy-js-dom-bridge` v1 → track `v2+` 1.0)

- **Papel:** motor web portátil por padrões abertos (HTML5, CSS3, Layout, Display List e JS sandboxed `CapyJS`) 100% independente de engine Linux/WebKit/Gecko e sem código específico de sites (`org.capyos.browser.text` + `org.capyos.browser.core`). Referencia `/home/henrique/src/firefox-ref` apenas como base técnica externa e oráculo de testes.
- **Entregue:** parser/display-list com `CAPY_DL_VIDEO`, `data:image/`, fallback shorthand `background:`, `CapyJS` (`querySelector`, `createElement`, `appendChild`, `className`, `.length`, `<video>.play/pause/paused`) sob `capy-js-dom-bridge` v1.
- **Trilha autônoma (Etapas 16B–17):** HTML5 tree builder completo, CSS3 Flexbox/Grid/Positioning/Variables/`@media`/`@font-face`, `CapyJS 2.0` (ES6+/TS-compat, `Observers`, `Range`/`Selection`, `contentEditable`, `fetch()`/CORS, `CanvasRenderingContext2D`, SVG), arenas `capy_mmap` e isolamento por aba/origem. **Etapa 16C:** remover `src/codecs/` depreciado, ignorar `build-cmake/`, alinhar `Makefile` (`all:`, `.PHONY:`) e `release_gate.py` (todas as chaves ABI), blindar `capypkg` contra arquivos não rastreados em `docs/`, unificar política de `User-Agent` e separar claramente shell desktop opcional (`app/`/`platform/`) do core freestanding.

### 22.4 `CapyCodecs` — `0.2.2` (ABIs `capy-codec-image` v2 + `capy-codec-audio` v1 + `capy-codec-video` v1)

- **Papel:** decoders puros freestanding em C11 sem syscalls (`BMP/PNG/JPEG/QOI/ICO/GIF/WebP`, `WAV/OGG-Vorbis/AAC/FLAC/WebM-Vorbis/Opus CELT`, `Y4M/MJPEG/AVI-MJPEG/GIF animado/H.264/VP8/VP9`).
- **Trilha autônoma (Etapas 16B–17):** demuxing incremental/Range fMP4 e WebM, `SVG`/`WebP`/`AVIF`/`APNG`, SSE2 (`avx2=0` compatível) e streaming limitado por container. **Etapa 16C:** eliminar acoplamento `aac_decode.c -> ../video/internal/mp4_demux.h`, remover `<string.h>` de `ico_decode.c`, resolver divisão de GIF animado, validar CRC-32 em `png_decode.c`, reconciliar `CAPYOS_HAVE_CAPYCODECS_VP9` (`video_caps.c` vs `test_vp9_inter.c`), ativar VP9/FLAC/ASan/UBSan/oráculos Vorbis/`make package` na CI, concluir contrato Opus 1.0, corrigir `THIRD_PARTY_NOTICES.md`, adicionar `.gitattributes` LF + strip de `\r` em `CAPY_PKG_VERSION` e empacotar vídeo (`org.capyos.codecs.video-core`).

### 22.5 `CapyAgent` — `0.1.0` (ABI `capy-agent-component-index` v2)

- **Papel:** formato de pacote, resolver SemVer/ABI, índice e assinador Ed25519 consumidos pelo `capypkg`.
- **Trilha autônoma (Etapa 16C):** metadados de múltiplos fluxos/chunks em streaming sem teto `8 MiB` (`CAPY_MANIFEST_PAYLOAD_MAX`), detecção real de ciclos via `capy_component_plan_*` em `publish_resolver.c`, leitura dinâmica de `VERSION` no `Makefile` e atualização de `SECURITY.md`/`docs/compatibility.md`.

### 22.6 `CapyAI` — `0.3.1` (ABI `capy-ai-core` artifact v0)

- **Papel:** encoder nativo on-device e orquestrador governado (`org.capyos.ai.assistant`, FunctionGemma `selector-full-v2` + `TaskPlan v1`).
- **Trilha autônoma (Etapa 16C):** entrega paralela dos `149` chunks, operação em container `Tier 3`, integração ao `CapySearch`, remoção de `capystate/` vazio, correção de `tests/functiongemma_encoder_harness.c` (`selector-full-v2`), inclusão de `selector-full-v2/*` no empacotamento quando requerido, `NOTICE` + fluxo `GEMMA-TERMS.txt`, validação/sanitização C11 de `capy_functiongemma*.c` e `experiments/functiongemma/test_lab.py` na CI e atualização de `docs/governed-orchestrator.md` (8 ferramentas) e `docs/compatibility.md` (split C99 vs C11).

### 22.7 `CapyLang` — `0.2.0` (ABI `capy-lang-host` v1 — entregue na Etapa 16)

- **Papel:** linguagem nativa própria (workspace Rust puro, sem acoplamento Linux/Mesa) + runtime C11 freestanding determinístico.
- **Trilha autônoma (Etapa 16C):** consolidar ownership único ou suíte KAT `bytecode-v0` compartilhada com `CapyOS/userland/lib/capylang-vm/`, substituir stubs (`gfx2d::*`, `fs::*`, `config::*`) por bindings reais sandboxed, re-exportar `E_INVALID_ASSIGN_TARGET`/`E_METHOD_ARITY` em `capy-emitter`, fixar `actions/cache` por SHA em `.github/workflows/rust.yml` e reconciliar `SECURITY.md`/`CONTRIBUTING.md`/`docs/`.

### 22.8 `CapyBenchmark` — `0.0.13` (ABI `capy-benchmark-report` v1 — integrado nas Etapas 16–17)

- **Papel:** harness portátil determinístico com coletor nativo `capy_benchmark_collector`, relatórios, thresholds e regressões de performance.
- **Trilha autônoma (Etapa 16C):** unificar/alinhar contrato com `CapyOS/sdk/include/capyos/benchmark.h`, corrigir `uint32_t seed` vs `64-bit` em `docs/compatibility.md`, adicionar `.gitattributes` LF + strip de `\r` em `CAPY_PKG_VERSION`, remover versão hardcoded do `Makefile` e atualizar `SECURITY.md`/`docs/`.

---

## 23. Próximo passo esperado

As **Etapas 1–16** estão implementadas e validadas nas branches de integração (`0.16.0+20261213` / baseline `0.16.1+20261221` + `CapyDisplay 2.0` / `Águas do Brasil` + `CapyLang v0.2.0` / SDK Nativo v1 / `CapyBenchmark v0.0.13`). As pendências de hardware físico da Etapa 11 (WiFi OTA e bateria física) seguem abertas para certificação em máquina real.

A sequência bloqueante até o **CapyOS 1.0** é: **Etapa 16B** (Navegador Web Autônomo 1.0 & Remoção de Tetos Monolíticos, §19B) → **Etapa 16C** (Desacoplamento Total, Autonomia Isolada de Repositórios, Limpeza de Legados & Reconciliação Pré-1.0, §19C) → **Etapa 17** (Hardening Final e Certificação 1.0, §20).
