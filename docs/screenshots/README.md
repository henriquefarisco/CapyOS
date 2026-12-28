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
| `aguas-2.0` | `0.16.2+20261228` (alpha) | Capturas ao vivo QEMU (`1280×800`, 2 GiB, 4 vCPUs, UEFI, E1000, HDA) — desktop Águas do Brasil, menu de contexto `248 px` sem truncamento, troca de papel de parede (`Igarapé`, `Vazante`, `Buriti` e imagem personalizada PNG do VFS), Gerenciador de Tarefas/Contêineres limpo após 3 ciclos × 10 aplicativos e CapyBrowser `0.8.3-alpha` |

## Estrutura atual

- `CapyUI/aguas-2.0/`
  - `desktop-aguas.png` — Desktop Águas do Brasil com Barra Global, Dock flutuante e Terminal
  - `dock-hover-gap.png` — Hover contínuo exatamente no vão entre ícones do Dock (`DOCK_GAP=12`)
  - `context-menu-aguas.png` — Menu de contexto translúcido Águas do Brasil (`248 px`, sem truncamento) com **Alterar papel de parede...**, ícones vetoriais, `Noto Sans` e navegação por teclado
  - `context-menu-dark.png` — Menu de contexto translúcido Águas do Brasil adaptado ao tema escuro
  - `wallpaper-switcher.png` — Ajustes → Aparência exibindo os cartões `Igarapé`, `Vazante`, `Buriti` e o botão **Escolher imagem...**
  - `wallpaper-vazante.png` — Troca ao vivo do papel de parede para o preset `Vazante`
  - `wallpaper-buriti.png` — Troca ao vivo do papel de parede para o preset `Buriti`
  - `wallpaper-custom.png` — Papel de parede personalizado aplicado a partir de PNG baixado para `/home/admin/Downloads/custom_wp.png`
  - `task-manager-clean.png` — Aba **Contêineres** após 3 ciclos completos × 10 aplicativos (apenas `Núcleo CapyOS` T0 e `Desktop Águas` T1 ativos, sem vazamentos)
  - `inline-prompt-br-accent.png` — Prompt inline arredondado aceitando acentos `br-abnt2` (`Ação`) em UTF-8 sem acionar overlays
  - `software-center-light.png` — Central de Programas (`0.1.0-alpha`) com aviso sobre listas de softwares confiáveis
  - `text-editor-save-as.png` — Editor de Texto com acentos `br-abnt2` (`Café ação você`) e diálogo **Salvar arquivo como** aberto via `Ctrl+S`
  - `browser-alpha-home.png` — Página inicial do Navegador Capy exibindo o selo `0.8.3-alpha`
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
