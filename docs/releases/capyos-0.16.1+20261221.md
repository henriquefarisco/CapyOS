# CapyOS 0.16.1+20261221

Data: `2026-12-21`
Canal: `stable` (pré-1.0 — todos os pacotes, desktop, visual, aplicativos, navegador e SDK seguem em fase alpha)

## Resumo da release

A build `0.16.1+20261221` consolida as Etapas 15 (CapyDisplay 2.0 e tema **Águas do Brasil**), 16 (ecossistema nativo com `CapyLang v0.2.0`, `CapyBenchmark v0.0.13` e SDK `0.1.0-alpha`) e os avanços de estabilização da Etapa 16B, além de migrar a numeração de pacotes do `CapyUI` para `0.29.0-alpha` (mantendo a tag histórica `v2.29.0` imutável e compatibilidade das ABIs `capy-ui-widget v2.22` e `capy-ui-desktop-session v1`).

### Pins coordenados

- `CapyUI`: `v0.29.0-alpha` (ABIs `capy-ui-widget v2.22` e `capy-ui-desktop-session v1`)
- `CapyBrowser`: `v0.8.1` (`0.8.1-alpha`, genérico por padrões web, sem lógica específica por domínio)
- `CapyCodecs`: `v0.2.1` (imagem, áudio WAV/Ogg-Vorbis e trilha vídeo H.264/AAC/VP8/fMP4)
- `CapyLang`: `v0.2.0` (`capy-lang-host v1`)
- `CapyBenchmark`: `v0.0.13` (`capy-benchmark-report v1`)
- `CapyAgent`: `v0.1.0` (`capy-agent-component-index v2`)
- `CapyAI`: `v0.3.1` (`capy-ai-core v0`)

### Principais entregas

- **Estabilização do sistema e desktop:** fallback automático do `CapyAI` para o planner nativo `capy-ai-core`; estabilidade DHCP/TCP/E1000 (`net-mode dhcp`, drenagem RX e GC de conexões); desligamento ACPI S5/SMP seguro; áudio multi-app sem saltos; preservação de pixels durante redimensionamento de janelas em carregamento; e `Dock` com hover contínuo (`DOCK_GAP=12`).
- **Acessibilidade, teclado ABNT2 e UX:** realocação das teclas virtuais `KEY_*` para `0x100..0x126` (eliminando colisões com acentos `á`, `é`, `ç`, `Ç`, `ã`, `ô`, `ê`), transporte CSI em ASCII, `Alt+Tab`, `Alt+F4`, `Ctrl+S`, `Ctrl+A..Z`, menu de contexto translúcido adaptado ao tema claro/escuro, ícones vetoriais na Área de Trabalho com criação/renomeação UTF-8, diálogo **Salvar como...** no Editor de Texto e aviso multilíngue na Central de Programas (`0.1.0-alpha`).
- **Núcleo do navegador autônomo (Etapa 16B):** carga ELF em disco via `CapyFS v3` (`CAPYBRW.ELF` com `LOAD RW` em `0x014eed10 < 0x04000000`), remoção de tetos monolíticos, parser HTML5/CSS3/CapyJS 2.0 ampliado, cookies RFC 6265/CORS/storage isolados por origem e retomada de fMP4 endurecida.
- **Documentação e limpeza:** READMEs multilíngues (PT-BR/EN/ES) nos 8 repositórios irmãos, arquitetura e galeria de capturas atualizadas em `docs/screenshots/CapyUI/aguas-2.0/`.

## Validação

- Host: `CapyUI validate` (`348/348`) + `lint-desktop-session`, `CapyBrowser validate`, `CapyCodecs validate`, `CapyAgent validate`, `CapyBenchmark validate`, `CapyOS test` (ASan/UBSan), `layout-audit --strict`, `version-audit`, `test-sdk-native-v1` (`0.1.0-alpha`), `all64` e `iso-uefi`.
- Hypervisors: QEMU (`2 GiB`, `4 vCPUs`, UEFI, E1000, `br-abnt2`) e VMware Workstation descartável (`2 GiB`, `4 vCPUs`, UEFI, E1000, `0` falhas).
- Assinatura Ed25519 de produção permanece sob custódia offline do mantenedor.
