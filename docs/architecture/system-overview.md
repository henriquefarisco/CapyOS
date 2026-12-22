# Visão Geral da Arquitetura — CapyOS

Este documento descreve a arquitetura vigente do **CapyOS** na trilha oficial `UEFI/GPT/x86_64` (checkpoint de desenvolvimento `0.16.0`, ainda em **fase alpha — abaixo da 1.0** para o sistema, desktop, camada visual e aplicativos). O sistema opera de forma **100% autônoma**, sem acoplamento de runtime com Linux, macOS ou Windows.

## Diagrama de Arquitetura

```mermaid
flowchart TB
  FW["Firmware UEFI (x86_64)"] --> BOOT["BOOTX64.EFI + Manifesto GPT/BOOT"]
  BOOT --> KRN["Kernel CapyOS (C11 freestanding, x86_64)"]

  subgraph CORE["Núcleo e Plataforma (Tier 0 — CORE_CRITICAL)"]
    SMP["SMP ACPI MADT / LAPIC / IOAPIC / IPI"]
    QOS["Scheduler 4-Tier QoS + Reserva Física RAM/CPU"]
    CONT["Containers capy-container-v1 + Watchdog + Force-Quit"]
    MEM["PMM / VMM / W^X / arenas lazy"]
    FS["CapyFS v3 (CPY3) + AES-XTS-256 + Merkle HMAC + VFS 64-bit"]
    NET["E1000 / NetVSC + ARP/IPv4/ICMP/UDP/DHCP/DNS/TCP + BearSSL TLS 1.2"]
    ACPI["ACPI XSDT/FADT/DSDT/AML + Energia S3/S5 + HDA Audio"]
    INP["Input Runtime (PS/2, USB HID, Hyper-V, EFI, COM1) — CSI + CP850/UTF-8"]
  end

  KRN --> CORE

  subgraph DESK["Experiência Gráfica (Tier 1 — DESKTOP_INTERACTIVE)"]
    COMP["Compositor Retido (CapyDisplay alpha) + Blur + SSE2 + Damage"]
    UI["CapyUI (Águas do Brasil) — Menu Bar, Dock, CapySearch, Espaços"]
    APPS["Apps Nativos (Arquivos, Editor, Terminal, Músicas, Programas, Tarefas, Ajustes, Calc, CapyAI)"]
  end

  CORE --> DESK

  subgraph RING3["Aplicações e Motores Isolados (Tier 2/3 — Ring-3)"]
    BRW["CapyBrowser (0.8.0-alpha) — HTML5/CSS3/DOM/CapyJS 2.0"]
    COD["CapyCodecs (0.2.0) — WAV, OGG/Vorbis, PNG/JPEG/WebP, H.264/AAC/VP8"]
    AI["CapyAI (0.3.1) — capy-ai-core + FunctionGemma 270M opcional"]
    LNG["CapyLang (0.2.0) — VM sandboxed + SDK nativo (0.1.0-alpha)"]
    PKG["capypkg + Instalador HTTPS paralelo (4 workers, SHA-256, Range)"]
  end

  DESK --> RING3
  CORE --> RING3
```

## 1. Trilha de Execução e Boot

- **Ativa:** `UEFI/GPT/x86_64` (`BOOTX64.EFI` → manifesto na partição `BOOT` ou fallback ESP → `kernel_main64`).
- **Handoff:** framebuffer linear, mapa de memória, RSDP ACPI e metadados de disco (`include/boot/handoff.h`).
- **Legado BIOS/MBR 32-bit:** fora do pipeline oficial de build e release.

## 2. Multiprocessamento, QoS e Containers

- **SMP x86-64:** descoberta via ACPI `MADT`, inicialização de APs com GDT/TSS/LAPIC timer e filas de execução por CPU.
- **Hierarquia QoS (4 tiers):** `CORE_CRITICAL` (Tier 0), `DESKTOP_INTERACTIVE` (Tier 1), `APP_CONTAINER` (Tier 2) e `BACKGROUND_WORKER` (Tier 3), com reserva física obrigatória para núcleo e desktop.
- **Isolamento (`capy-container-v1`):** quotas individuais de RAM, CPU, descritores e janelas, OOM seletivo, watchdog de heartbeat e encerramento forçado (`Ctrl+Alt+Esc` ou aba `Containers` no Gerenciador de Tarefas).

## 3. Armazenamento — CapyFS v3 (`CPY3`)

- **Volume `DATA` cifrado:** `AES-XTS-256` em blocos de `4 KiB`, com *batching* contíguo de `64 KiB` (`AHCI`, `NVMe 64-bit` e Hyper-V `StorVSC`).
- **CapyFS v3:** Allocation Groups de `128 MiB`, inodes de `256 B`, arquivos inline `<= 128 B`, árvore B+ de extents com Merkle `HMAC-SHA256` + `CRC32C`, `reflink` CoW, diretórios `SipHash-2-4` e `fsck_v3` em streaming com memória constante (`<= 256 KiB`).
- **Compatibilidade:** montagem retrocompatível de volumes CapyFS v2 com replay seguro de WAL.

Consulte [`capyfs-v3-architecture.md`](capyfs-v3-architecture.md) para os detalhes em disco.

## 4. Rede, Segurança e Energia

- **Rede x86-64:** `E1000` (com recuperação `CTRL_SLU` e descarte seguro de descritores com erro) e Hyper-V `NetVSC`/RNDIS; camadas ARP, IPv4, ICMP, UDP, DNS, DHCP (com fallback `siaddr` e serialização de renovação), TCP (com coleta periódica de sockets em `FIN_WAIT`/`LAST_ACK`/`TIME_WAIT`), socket BSD-like e TLS 1.2 (`BearSSL`).
- **Autenticação e criptografia:** `/etc/users.db` com salt por usuário e `PBKDF2-HMAC-SHA256`, CSPRNG interno, `SHA-256/512`, `BLAKE2b`, `Ed25519` e `X25519`.
- **Energia ACPI:** leitura de bateria/AC/térmica via AML limitado, `power-status`, `power-suspend` (S3) e desligamento S5 limpo com parada prévia de APs (`smp_halt_other_cpus`) e detecção de hypervisor VMware para evitar portas legadas `0x604`/`0xB004`.

## 5. Entrada, Teclado ABNT2 e Acessibilidade

- **Separação estrita entre texto e teclas especiais:** todas as constantes `KEY_*` residem em `0x100..0x126` (`include/drivers/input/keyboard_layout.h`), e o runtime de entrada emite sequências ASCII CSI (`ESC [ ...`) para navegação e atalhos (`Super`, `Ctrl/Alt/Super+Espaço`, `Super+Tab`, `Alt+Tab`, `Alt+F4`, `Ctrl+Alt+Esc`, `Ctrl+Alt+F1`).
- **Sem colisão com acentos BR:** bytes CP850 (`0x80..0xFF`, incluindo `á`, `é`, `â`, `ê`, `ô`, `ç`, `Ç`, `ã`, `õ`, `ü`) trafegam livres e são convertidos para UTF-8 via `keyboard_compose_cp850_to_utf8()` antes da renderização proporcional `Noto Sans` em campos de texto (`inline_prompt`, `text_editor`, `capy_search`, diálogo **Salvar como**).
- **Atalhos e navegação por teclado:** `AltGr` separado de `Alt` esquerdo, `CapsLock` suportado, `Ctrl+A..Z` funcional em `polling.c`, navegação `↑`/`↓`/`Enter`/`Esc` em menus de contexto e `Ctrl+S` (abrindo **Salvar como...** para arquivos sem diretório).

## 6. Subsistema Gráfico, Áudio e Navegador

- **Compositor e shell:** compositor retido com cantos arredondados SDF, sombras suaves, backdrop blur em cache, composição SSE2, ícones vetoriais e fonte proporcional `Noto Sans`. O shell **Águas do Brasil** oferece temas claro/escuro ortogonais, Dock com ampliação contínua mesmo nos vãos (`DOCK_GAP=12`), menus de contexto e prompts inline adaptados ao tema, ícones vetoriais de pasta/arquivo na Área de Trabalho e aviso explícito de fase alpha na Central de Programas.
- **Áudio:** driver Intel HDA com serviço dedicado de mixagem, decodificação assíncrona WAV/OGG via `CapyCodecs` nos núcleos secundários, tolerância a transientes e caminho rápido `O(1)` para streams ativos.
- **Navegador (`CapyBrowser`):** carregado em disco (`/system/bin/capybrowser.elf`), separado por contratos genéricos de padrões web (HTML5, CSS3, DOM, `CapyJS 2.0`, cookies/CORS, privacidade genérica e mídia progressiva/fMP4), sem lógica específica por site.

## 7. Fronteiras Entre Repositórios

| Repositório | Responsabilidade | Contrato / ABI |
| --- | --- | --- |
| `CapyOS` | Kernel, drivers, compositor, VFS/CapyFS v3, rede/TLS, containers, SDK | `capyos-base v3`, `capy-compositor-v2`, `capy-container-v1`, `sdk-capyos-v1` |
| `CapyUI` | Modelo de widgets retido, sessão desktop e apps embutidos | `capy-ui-widget v2.22`, `capy-ui-desktop-session v1` |
| `CapyBrowser` | Parser HTML5, CSS3, layout, DOM, `CapyJS 2.0`, Web APIs genéricas | `capy-browser-core`, `capy-js-dom-bridge` |
| `CapyCodecs` | Decodificação portátil de imagem, áudio e vídeo | `capy-codec-image`, `capy-codec-audio`, `capy-codec-video` |
| `CapyAI` | Pipeline e runtime determinístico (`capy-ai-core` + modelo opcional) | `capy-ai-core` |
| `CapyAgent` | Índices, manifestos e verificação de pacotes | `capy-agent-component-index` |
| `CapyLang` | Compilador, VM sandboxed e benchmarks | `capy-lang-host v1` |
| `CapyBenchmark` | Harness e validação determinística de métricas | `capy-benchmark-report v1` |

Consulte o plano ativo em [`../plans/active/capyos-master-plan.md`](../plans/active/capyos-master-plan.md) e o status em [`../plans/STATUS.md`](../plans/STATUS.md).
