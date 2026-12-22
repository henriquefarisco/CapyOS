# Screenshots do CapyOS

Os screenshots oficiais agora seguem a versao da interface, nao a versao
da release. Uma nova pasta so deve ser criada quando houver mudanca visual
ou de layout que justifique comparar a UI.

## Regra

- colecoes visuais ficam em `docs/screenshots/CapyUI/<versao-ui>/`
- releases sem mudanca visual apontam para a mesma versao de CapyUI
- releases com mudanca visual aguardam uma nova captura oficial antes de
  trocar o ponteiro do README raiz
- pastas por release (`0.8.0-alpha.X/`) nao devem ser recriadas para evitar
  duplicacao de PNGs identicos

## Versoes de interface

| CapyUI | Releases cobertas | Status |
| --- | --- | --- |
| `v1` | `0.8.0-alpha.1` ate `0.8.0-alpha.4` | Capturas oficiais |
| `v2` | `0.8.0-alpha.5` ate `0.8.0-alpha.103` | Pendente |
| `v3` | `0.8.0-alpha.104` ate `0.8.0-alpha.112` | Pendente — mudanca visual aguardando captura oficial |
| `v4` | `0.8.0-alpha.113` ate `0.8.0-alpha.218` | Pendente — Start Menu com scroll, toolbar revisada, DnD e preview de loginwindow aguardam captura oficial |
| `v1.1` | `0.8.0-alpha.238` | Capturas oficiais — desktop com Settings, Task Manager, Text Editor, File Manager e terminal |
| `aguas-2.0` | `0.16.0+20261213` (alpha — pré-commit) | Capturas ao vivo QEMU (`1280×800`, 2 GiB, 4 vCPUs, UEFI, E1000, HDA, `br-abnt2`) — desktop Águas do Brasil, Dock contínuo, menu de contexto (claro e escuro), prompt inline/ícones vetoriais com acentos UTF-8, Central de Programas, Editor Salvar como..., CapyAI, `net-mode dhcp`, música multi-app e CapyBrowser `0.8.0-alpha` |

## Estrutura atual

- `CapyUI/aguas-2.0/`
  - `desktop-aguas.png` — Desktop Águas do Brasil com Barra Global, Dock flutuante e Terminal
  - `dock-hover-gap.png` — Hover contínuo exatamente no vão entre ícones do Dock (`DOCK_GAP=12`)
  - `context-menu-aguas.png` — Menu de contexto translúcido Águas do Brasil no tema claro com ícones vetoriais, `Noto Sans` e navegação por teclado
  - `context-menu-dark.png` — Menu de contexto translúcido Águas do Brasil adaptado ao tema escuro
  - `inline-prompt-br-accent.png` — Prompt inline arredondado aceitando acentos `br-abnt2` (`Ação`) em UTF-8 sem acionar overlays
  - `software-center-light.png` — Central de Programas (`0.1.0-alpha`) com aviso sobre listas de softwares confiáveis
  - `text-editor-save-as.png` — Editor de Texto com acentos `br-abnt2` (`Café ação você`) e diálogo **Salvar arquivo como** aberto via `Ctrl+S`
  - `browser-alpha-home.png` — Página inicial do Navegador Capy exibindo o selo `0.8.0-alpha`
  - `capyai-action.png` — CapyAI gráfico executando `"listar arquivos"` com fallback nativo funcional
  - `terminal-dhcp.png` — `capyai listar arquivos` e `net-mode dhcp` obtendo lease real (`10.0.2.15`, `drop=0`)
  - `media-player-multiapp.png` — Reprodutor de Mídia aberto sob carga de múltiplos apps (`hda.wav` 48 kHz contínuo)
  - `browser-resize-loading.png` — CapyBrowser maximizado durante requisição HTTP lenta preservando conteúdo
  - `browser-resize-loaded.png` — CapyBrowser maximizado após conclusão do carregamento HTTP
  - `browser-acid-parity.png` — Teste ácido web no CapyBrowser (paridade visual e JS ES6+ com Firefox)

- `CapyUI/v1/`
  - `login-system.png`
  - `bootstage1-iso.png`
  - `bootstage1-iso-config1.png`
  - `bootstage1-iso-config2.png`
  - `desktop-browser1.png`
  - `desktop-browser2.png`
  - `desktop-apps.png`
  - `desktop-terminal-dhcp.png`
  - `desktop-version.png`
- `CapyUI/v1.1/`
  - `desktop-version1.png`
  - `desktop-version.png`
  - `desktop-terminal.png`
