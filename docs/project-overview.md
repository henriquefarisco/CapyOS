# Visão Técnica do Projeto

Este documento concentra a visão técnica resumida do **CapyOS**. O `README.md` principal permanece direto; detalhes de status, compatibilidade, arquitetura e roadmap ficam em `docs/`.

> **Status de versão:** todo o ecossistema CapyOS (sistema base, desktop, camada visual, aplicativos, navegador, SDK e pacotes) está em **fase alpha (abaixo de `1.0`)**.

## Escopo Atual

- Trilha oficial: `UEFI/GPT/x86_64` (`BOOTX64.EFI` → kernel ELF64 freestanding em C11).
- Independência total de runtime em relação a Linux, macOS ou Windows.
- Desktop gráfico **Águas do Brasil** com login gráfico, temas claro/escuro, Dock contínuo, Central de Controle, `CapySearch`, Espaços e 10 aplicativos nativos.
- Multiprocessamento SMP x86-64, scheduler 4-tier QoS com reserva física para núcleo/desktop e containers `capy-container-v1`.
- Persistência cifrada em disco com **CapyFS v3 (`CPY3`)** sobre `AES-XTS-256` (compatível com volumes v2).
- Instalador UEFI paralelo (`4` workers HTTPS por padrão, verificação SHA-256 incremental e retomada por HTTP Range).

## Compatibilidade

| Ambiente | Estado |
| --- | --- |
| VMware UEFI + E1000 | Trilha principal de validação |
| QEMU/OVMF + E1000 | Laboratório e smoke automatizado (`2 GiB`, `4 vCPUs`, HDA) |
| Hyper-V Geração 2 UEFI | Validado em `StorVSC`/`NetVSC`/`SynthHID` (gates dedicados de release seguem com VMware) |
| BIOS/MBR 32-bit | Legado, fora do pipeline de release |

## Principais Subsistemas

### Boot, Kernel e Containers
- Boot UEFI/GPT com handoff de framebuffer, mapa de memória e tabelas ACPI.
- SMP (`MADT`/`LAPIC`/`IOAPIC`/`IPIs`), filas por CPU, reserva física de RAM/CPU para Core e Desktop, watchdog e **Forçar Encerramento** (`Ctrl+Alt+Esc`).
- Energia ACPI (bateria/AC/térmica, Suspend-to-RAM S3 e desligamento S5 limpo com parada prévia dos APs).

### Armazenamento e Segurança
- **CapyFS v3** (`128 MiB` AGs, inodes de `256 B`, arquivos inline `<= 128 B`, Merkle B+Tree autenticada, `reflink` CoW, `SipHash-2-4` e `fsck_v3` em streaming `<= 256 KiB`).
- Banco `/etc/users.db` com `PBKDF2-HMAC-SHA256`, CSPRNG interno, `SHA-256/512`, `BLAKE2b`, `ChaCha20-Poly1305`, `X25519` e `Ed25519`.

### Rede, Áudio e Navegador
- `E1000`, `NetVSC`/RNDIS, pilha ARP/IPv4/ICMP/UDP/DHCP/DNS/TCP, sockets e **BearSSL TLS 1.2**.
- Intel HDA com mixagem dedicada, decodificação WAV/OGG em núcleos secundários via `CapyCodecs` e caminho rápido `O(1)`.
- **CapyBrowser** (`0.8.0-alpha`, carregado em disco como `/system/bin/capybrowser.elf`), baseado em padrões web genéricos (HTML5, CSS3, DOM, `CapyJS 2.0`, cookies/CORS, privacidade e mídia).

### Entrada, Teclado ABNT2 e Desktop
- Constantes `KEY_*` movidas para `0x100..0x126` e atalhos emitidos via sequências ASCII CSI (`ESC [ ...`), eliminando colisões com acentos do teclado brasileiro ABNT2 (`á`, `é`, `ç`, `Ç`, `ã`, `ô`, `ê`, etc.).
- Conversão CP850 → UTF-8 nos campos de texto proporcionais (`Noto Sans`), suporte a `AltGr`, `CapsLock`, `Ctrl+S`/`Ctrl+A..Z`, `Alt+Tab`, `Alt+F4` e navegação por teclado em menus de contexto.
- Menu de contexto e prompts inline adaptados aos temas claro e escuro, ícones vetoriais de pasta/arquivo na Área de Trabalho, janela **Salvar como...** no Editor de Texto e aviso de fase alpha na Central de Programas.

## Estado por Domínio

| Domínio | Estado atual | Classificação |
| --- | --- | --- |
| Boot UEFI/GPT + Instalador paralelo | Ativo com smokes QEMU/VMware | alpha avançado |
| CapyFS v3 + AES-XTS-256 | Ativo (com compatibilidade v2) | alpha avançado |
| SMP Multicore + Containers QoS | Ativo e validado em 4 vCPUs | alpha avançado |
| Rede x86-64 (`E1000`, DHCP, TCP, TLS 1.2) | Ativo com drenagem RX/GC periódica | alpha |
| Áudio Intel HDA + WAV/OGG | Ativo sob carga multi-app | alpha |
| Desktop Águas do Brasil (`CapyUI`) | Ativo com temas claro/escuro e ABNT2 UTF-8 | alpha |
| Navegador (`CapyBrowser` + `CapyJS 2.0`) | Em execução (Etapa 16B — paridade web) | alpha |
| CapyAI (`capy-ai-core` + modelo opcional) | Ativo com fallback automático | alpha |
| Central de Programas | Aviso exibido; listas confiáveis pendentes | alpha |

## Validação

```bash
export PATH="$HOME/cross/bin:$PATH"
make -C CapyOS -j8 TOOLCHAIN64=elf test layout-audit version-audit all64 iso-uefi
make -C CapyUI validate
make -C CapyUI lint-desktop-session CAPYOS_INCLUDE=../CapyOS/include
```

## Roadmap e Referências

- Plano-mestre ativo: [`plans/active/capyos-master-plan.md`](plans/active/capyos-master-plan.md)
- Status executivo: [`plans/STATUS.md`](plans/STATUS.md)
- Execução da Etapa 16B: [`plans/etapa-16b-execucao.md`](plans/etapa-16b-execucao.md)
- Visão de arquitetura e diagrama: [`architecture/system-overview.md`](architecture/system-overview.md)
- Referência do CapyCLI: [`reference/cli-reference.md`](reference/cli-reference.md)
