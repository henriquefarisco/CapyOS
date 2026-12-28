# CapyOS

![CapyOS symbol](assets/branding/icon.svg)

> **Status:** Todo o ecossistema (sistema, desktop, camada visual, aplicativos, navegador, SDK e pacotes) encontra-se em **fase alpha (abaixo da `1.0`)**.

---

## 🇧🇷 Português

**CapyOS** é um sistema operacional autônomo, open source, focado na trilha `UEFI/GPT/x86_64` (C11 freestanding, sem acoplamento de runtime com Linux, macOS ou Windows). O projeto implementa boot UEFI, kernel próprio, SMP multicore, containers por aplicativo, desktop gráfico **Águas do Brasil**, sistema de arquivos cifrado **CapyFS v3**, pilha de rede/TLS 1.2, áudio HDA, navegador nativo **CapyBrowser** e pipeline de validação automatizado.

Versao de referencia: `0.16.2` (build `0.16.2+20261228`; alpha `< 1.0` — ver [`VERSION.yaml`](VERSION.yaml) e [notas da release](docs/releases/capyos-0.16.2+20261228.md)).

## 🇺🇸 English

**CapyOS** is an autonomous, open-source operating system targeting `UEFI/GPT/x86_64` (freestanding C11, zero Linux/macOS/Windows runtime coupling). It delivers UEFI boot, SMP multicore scheduling, per-app isolation containers, the **Águas do Brasil** desktop shell, encrypted **CapyFS v3** storage, TCP/IP + BearSSL TLS 1.2 networking, Intel HDA audio, the native **CapyBrowser** engine, and automated host/QEMU/VMware validation. All OS, desktop, visual, app, browser, and SDK packages are currently **alpha (`< 1.0`)**.

## 🇪🇸 Español

**CapyOS** es un sistema operativo autónomo de código abierto enfocado en `UEFI/GPT/x86_64` (C11 freestanding, sin dependencias de ejecución de Linux, macOS ni Windows). Incluye arranque UEFI, planificación SMP multinúcleo, contenedores por aplicación, el entorno gráfico **Águas do Brasil**, almacenamiento cifrado **CapyFS v3**, red TCP/IP + TLS 1.2, audio HDA y el navegador nativo **CapyBrowser**. Todos los paquetes, entorno gráfico y aplicaciones permanecen en **fase alpha (`< 1.0`)**.

---

## Arquitetura / Architecture

```mermaid
flowchart TB
  UEFI["UEFI (BOOTX64.EFI)"] --> KRN["Kernel x86_64 (C11 freestanding)"]
  KRN --> SMP["SMP + QoS 4-Tier + Containers capy-container-v1"]
  KRN --> FS["CapyFS v3 (CPY3) + AES-XTS-256 + Merkle HMAC"]
  KRN --> NET["E1000 / NetVSC + DHCP/DNS/TCP + BearSSL TLS 1.2"]
  KRN --> INP["ABNT2 / US Input (CSI + CP850->UTF-8, KEY_* >= 0x100)"]
  SMP --> UI["CapyUI (Águas do Brasil, claro/escuro, Dock contínuo)"]
  UI --> BRW["CapyBrowser (0.8.3-alpha) + CapyCodecs (0.2.3-alpha)"]
  UI --> AI["CapyAI (0.3.1, fallback nativo capy-ai-core)"]
```

Veja o diagrama completo em [`docs/architecture/system-overview.md`](docs/architecture/system-overview.md).

## Destaques Técnicos

- **Boot e instalador:** `UEFI/GPT/x86_64`, instalador paralelo com `4` workers HTTPS por padrão, verificação SHA-256 incremental e retomada por HTTP Range.
- **SMP e containers:** descoberta ACPI `MADT`, filas por CPU, reserva física de RAM/CPU para Core e Desktop, watchdog e encerramento forçado (`Ctrl+Alt+Esc`).
- **Desktop Águas do Brasil (`CapyUI 0.29.1-alpha`):** temas claro e escuro ortogonais, **troca de papel de parede** (`Igarapé`, `Vazante`, `Buriti` ou imagem personalizada PNG/JPEG/BMP do VFS com validação fail-closed e atalhos no menu de contexto), Dock com ampliação contínua inclusive nos vãos (`DOCK_GAP=12`), menu de contexto translúcido (`248 px`, sem truncamento) adaptado ao tema com navegação por teclado (`↑`/`↓`/`Enter`/`Esc`), ícones vetoriais de pasta/arquivo na Área de Trabalho e prompts inline arredondados em UTF-8.
- **Teclado brasileiro ABNT2 e acessibilidade:** constantes `KEY_*` separadas do intervalo de bytes (`0x100..0x126`) e atalhos emitidos via sequências ASCII CSI (`ESC [ ...`) — acentos (`á`, `é`, `â`, `ê`, `ô`, `ç`, `Ç`, `ã`, `õ`, `ü`) nunca mais ativam overlays e são convertidos para UTF-8 na fonte `Noto Sans`. Suporte a `AltGr`, `CapsLock`, `Ctrl+A..Z`, `Alt+Tab`, `Alt+F4` e `Ctrl+S`.
- **Apps refinados:** **Editor de Texto** com janela **Salvar como...** para arquivos sem caminho (`untitled.txt`, atalhos de pasta, validação e atualização imediata dos ícones da Área de Trabalho) e **Central de Programas** com aviso multilíngue informando que listas de softwares confiáveis serão adicionadas em breve.
- **Estabilidade de rede, energia e áudio:** fallback automático do `CapyAI` para `capy-ai-core`, drenagem RX/GC periódico de sockets TCP e retries DHCP, desligamento ACPI S5 limpo com parada de APs (`smp_halt_other_cpus`) e detecção de VMware, áudio HDA estável sob carga multi-app e preservação de superfície ao redimensionar janelas durante carregamento.
- **CapyFS v3 (`CPY3`):** 64-bit, Allocation Groups de `128 MiB`, inodes de `256 B`, arquivos inline `<= 128 B`, Merkle B+Tree autenticada, `reflink` CoW, `SipHash-2-4` e `fsck_v3` em streaming (`<= 256 KiB` RAM), compatível com CapyFS v2.
- **CapyBrowser (`0.8.3-alpha`):** carregado em disco (`/system/bin/capybrowser.elf`), baseado em padrões web genéricos (HTML5, CSS3, DOM, `CapyJS 2.0`, protótipos built-in ECMA-262, DevTools `Console`/`Errors`/`Network`, cookies/CORS, privacidade e mídia), sem código específico por domínio.
- **SDK nativo (`0.1.0-alpha`):** `sdk/include/capyos/abi.h` e pacotes de exemplo alinhados abaixo de `1.0`.

Clientes `0.10.0` continuam exigindo recuperação offline assinada pela ponte `0.11.2` antes de receber kernels maiores ([procedimento](docs/operations/signed-offline-recovery.md)).

## Capturas Reais / Live Screenshots

![Desktop Águas do Brasil](docs/screenshots/CapyUI/aguas-2.0/desktop-aguas.png)

| Menu de Contexto (Claro) | Dock (hover no vão) |
| --- | --- |
| ![Menu de Contexto](docs/screenshots/CapyUI/aguas-2.0/context-menu-aguas.png) | ![Dock hover gap](docs/screenshots/CapyUI/aguas-2.0/dock-hover-gap.png) |

| Troca de Papel de Parede (Presets & PNG) | Papel de Parede Personalizado |
| --- | --- |
| ![Seletor de papel de parede](docs/screenshots/CapyUI/aguas-2.0/wallpaper-switcher.png) | ![Papel de parede personalizado](docs/screenshots/CapyUI/aguas-2.0/wallpaper-custom.png) |

| Preset Vazante | Contêineres após 3 ciclos × 10 apps |
| --- | --- |
| ![Wallpaper Vazante](docs/screenshots/CapyUI/aguas-2.0/wallpaper-vazante.png) | ![Gerenciador de Tarefas limpo](docs/screenshots/CapyUI/aguas-2.0/task-manager-clean.png) |

| CapyAI executando ação | Terminal (`net-mode dhcp`) |
| --- | --- |
| ![CapyAI ação](docs/screenshots/CapyUI/aguas-2.0/capyai-action.png) | ![Terminal DHCP](docs/screenshots/CapyUI/aguas-2.0/terminal-dhcp.png) |

| Músicas + múltiplos apps | CapyBrowser (resize carregando) |
| --- | --- |
| ![Músicas multi-app](docs/screenshots/CapyUI/aguas-2.0/media-player-multiapp.png) | ![Browser resize loading](docs/screenshots/CapyUI/aguas-2.0/browser-resize-loading.png) |

| Central de Programas (alpha) | Editor — Salvar arquivo como |
| --- | --- |
| ![Central de Programas](docs/screenshots/CapyUI/aguas-2.0/software-center-light.png) | ![Editor Salvar como](docs/screenshots/CapyUI/aguas-2.0/text-editor-save-as.png) |

| Menu de Contexto (Escuro) | Prompt inline + ABNT2 (`Ação`) |
| --- | --- |
| ![Menu escuro](docs/screenshots/CapyUI/aguas-2.0/context-menu-dark.png) | ![Prompt ABNT2](docs/screenshots/CapyUI/aguas-2.0/inline-prompt-br-accent.png) |

Catálogo completo: [`docs/screenshots/README.md`](docs/screenshots/README.md) · [`docs/screenshots/CapyUI/aguas-2.0/`](docs/screenshots/CapyUI/aguas-2.0/).

## Build Rápido & Validação / Quick Build & Validation

```bash
./install-linux.sh
export PATH="$HOME/cross/bin:$PATH"
make -j8 TOOLCHAIN64=elf test
make layout-audit
make version-audit
make -j8 TOOLCHAIN64=elf all64
make iso-uefi TOOLCHAIN64=elf
```

Não execute `make` com `sudo` dentro do workspace.

## Documentação / Documentation

- [Índice geral](docs/README.md)
- [Visão técnica do projeto](docs/project-overview.md)
- [Arquitetura e diagrama Mermaid](docs/architecture/system-overview.md)
- [Arquitetura do CapyFS v3](docs/architecture/capyfs-v3-architecture.md)
- [Plano-mestre ativo](docs/plans/active/capyos-master-plan.md) · [Status](docs/plans/STATUS.md) · [Etapa 16B](docs/plans/etapa-16b-execucao.md)
- [Matriz de compatibilidade cross-repo](docs/reference/integration/compatibility-matrix.md)
- [Referência do CapyCLI](docs/reference/cli-reference.md)
- [Notas de release](docs/releases/README.md)

## Licença / License

Apache-2.0 — [`LICENSE`](LICENSE) · [`NOTICE`](NOTICE) · [`BRANDING.md`](BRANDING.md) · [`LAWFUL_USE.md`](LAWFUL_USE.md).

Desenvolvedor principal: Henrique Schwarz Souza Farisco.
