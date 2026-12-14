# Etapa 15 — `CapyDisplay 2.0` (`capy-compositor-v2`) e Desktop `Águas do Brasil` (`CapyUI`)

Data de aceite: `2026-12-14`  
Branches locais validadas: `CapyOS` (`feat/etapa15-capydisplay2-aguas-do-brasil`) + `CapyUI` (`feat/etapa15-aguas-do-brasil-shell`)  
ABI preservadas: `capy-compositor-v2` (aditivo), `capy-ui-widget v2.22` (`348` contratos), `capy-ui-desktop-session v1`  
Dependências externas até 1.0: **0** (100% autônomo em núcleo e userland; `avx2=0`, zero Linux/Wayland/Mesa/Windows/macOS)

---

## 1. Resumo arquitetural entregue

1. **Motor Gráfico `CapyDisplay 2.0` (`CapyOS/src/gui/core/` + `src/drivers/gpu/`):**
   - `compositor_v2_buffers.c`, `compositor_v2_color.c`, `compositor_v2_effects.c`: compositor retido em camadas com triple-buffer no PMM respeitando as reservas físicas `Tier 0` / `Tier 1`, regiões de dano (*damage tracking*) com equivalência parcial (`A6`), *alpha blending* linearizado, geometria arredondada via SDF analítico, sombras com LUT de atenuação + `comp2_blend_scanline` SSE2, *backdrop blur* multi-resolução com cache preservado para Barra Global, Dock e Espaços e vibração cromática translúcida, além de degradação automática graciosa quando o orçamento de memória aperta.
   - `compositor_v2_tiles.c`, `compositor_v2_wallpaper.c`, `compositor_v2_anim.c`: composição por *tiles* distribuída nos APs via `scheduler_work_submit_idle_ap()` sobre pilhas próprias de `64 KiB` no `Tier 1`, cópia e upscale SSE2 4× desenrolado, cache pré-aquecido dos 3 papéis de parede nativos (`Igarapé`, `Vazante`, `Buriti`) com LUT de brilho, e animações suaves em 60 FPS de abertura/fechamento/minimização de janelas e transição horizontal de Espaços.
   - `compositor_render.c`: culling de janelas totalmente ocluídas por superfícies opacas acima no Z-order, supressão de janelas sob Visão de Janelas/Espaços, limitação adaptativa de pinturas `on_paint()` sujas por quadro no modo `Águas do Brasil` (`<= 3` janelas e teto de `2,5 ms`, com reagendamento imediato via `comp_dirty_append_rect`), exportação do recorte de quadro ativo (`comp2_render_clip`) e apresentação unificada SMP SSE2 tanto no `VirtIO-GPU 2D` quanto no `GOP`.
   - `compositor_assets.c`, `font_proportional.c`, `assets/display/`: atlas binário embarcado (`display_assets.S`) com **Noto Sans** proporcional AA 8 bits (SIL OFL 1.1, sem cortes tipográficos e com acentuação PT-BR completa), **48 ícones vetoriais em ponto fixo Q8.8 `CPYV v2`** baseados nos glifos Line 01 (CC0 1.0) e **18 ponteiros HD 8 bits `CPYC v2`** (Kenney Cursor Pack 1.1, CC0 1.0), além de placas coloridas em alta definição para os 10 aplicativos.
   - `virtio_gpu.c`, `vmware_svga.c`, `gpu_core.c`: aceleração nativa 2D no QEMU (`virtio-2d` com batching `TRANSFER_TO_HOST_2D + RESOURCE_FLUSH`), suporte a `VMware SVGA II` e `Bochs VBE`, **troca dinâmica de resolução de monitor em tempo real** com persistência em `config.ini` e caminho UEFI `GOP` com SSE2 (`avx2=0` mantido em todo o kernel/compositor).
   - `login_screen_aguas.c`: tela gráfica de seleção de usuário e autenticação alinhada à identidade visual `Águas do Brasil` quando o pacote desktop está instalado.

2. **Desktop `Águas do Brasil` & Aplicativos Atualizados (`CapyUI/src/desktop/` + `src/apps/`):**
   - `aguas_shell.c`, `menubar.c`, `capy_menu.c`, `dock.c`, `dock_preview.c`, `control_center.c`, `capy_search.c`, `workspaces.c`: Barra de Menu Global no topo (menu da aplicação em foco, relógio com cache RTC 1 Hz, badges de rede/som/bateria/Espaços/Busca/Controle), Dock centralizada com **ampliação estilo macOS ao passar o ponteiro** (ativável/desativável em Ajustes), **edição de atalhos da Dock** (fixar/desafixar, reordenar esquerda/direita, restaurar padrão com persistência em `config.ini`), indicadores de foco/execução e popover de pré-visualização com proteção para janelas privadas, **Central de Controle**, **CapySearch** integrado ao `CapyAI` (bloqueando diretórios protegidos do sistema), **Espaços / Visão de Janelas** com miniaturas em tempo real, **Menu Capivara** em cascata e estados visuais de hover/clique em toda a interface.
   - `file_manager_aguas.c`, `settings_aguas.c`, `task_manager_aguas.c`, `media_player.c`: layouts de alta definição com modo **Claro/Escuro estritamente ortogonal** (não altera papel de parede, cor de destaque ou estilo de barra), aba **Aparência -> Monitor** para troca ao vivo de resolução, pastas padrão do usuário (`/home/<user>/Desktop`, `Documentos`, `Downloads`, `Imagens`, `Musicas`, `Videos`) com bloqueio de acesso aos diretórios de sistema (`/system`, `/bin`, `/sbin`, `/etc`, `/var`), atalhos de emergência da Etapa 14 (`Ctrl+Alt+Esc`, `Ctrl+Alt+F1`), reservas PMM e isolamento por container (`capy-container-v1`).

---

## 2. Verificações de host, contratos, payload e ISO

| Gate / Artefato | Comando | Resultado observado |
|---|---|---|
| Contratos `CapyUI`, lint `-pedantic` & `capypkg` | `make -C CapyUI validate lint-desktop-session CAPYOS_INCLUDE=../CapyOS/include package` | `PASS` (`348` contratos de widget, contratos de logout/media-player/container-monitor, `-std=c11 -Wall -Wextra -Werror -pedantic` sem avisos) |
| Suíte Host `CapyOS` (ASan/UBSan + áudio + layout + versão) | `make -C CapyOS -j8 test audio-selftest layout-audit version-audit` | `PASS` (`test-compositor-v2-effects` A6/A7, `test_widget_damage`, `test_overlay_damage`, `audio-selftest`, `layout-audit --strict` sem avisos; `compositor_render.c` = `877` linhas, `compositor_v2_effects.c` = `851` linhas) |
| Build núcleo mínimo `core-only` | `make -C CapyOS PROFILE=core-only -j8 all64 TOOLCHAIN64=host` | `PASS` (código `0`) |
| Build `full`, orçamento de payload & ISO UEFI | `make -C CapyOS PROFILE=full -j8 all64 TOOLCHAIN64=host && make -C CapyOS verify-update-payload-budget iso-uefi manifest64 verify-release-checksums TOOLCHAIN64=host` | `PASS`: `capyos64.bin` = `7.974.768` bytes (`<= 8.388.608`, SHA-256 `48955dbb2abb8dd63a0b91c61c9756277c83566ad0aa891588fe96f4a0c0b826`); `CapyOS-Installer-UEFI.iso` = `25.348.096` bytes (SHA-256 `adf43a3f0f473b98de4271b80050dbef735c8b8d80954d4a0adb43b5ca2e7a05`) |

---

## 3. Validação visual e de 60 FPS (`compositor-v2`)

Executado em `make -C CapyOS smoke-x64-qemu-virtio-gpu-effects TOOLCHAIN64=host` (**QEMU TCG em software puro**, `--gpu both`) e `make -C CapyOS smoke-x64-vmware-compositor-60fps TOOLCHAIN64=host` (4 vCPUs, 1 GiB RAM):

| Ambiente | Backend | `paint_max_us` | `p95_us` | `cursor_max_us` | `dropped` | `blur_hits` | `smp_tiles` | `degradation` | `avx2` | `pass` |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| QEMU TCG (`virtio-vga`) | `virtio-2d` | `12857 us` | `5966 us` | `12956 us` | `0` | `24` | `249` | `0` | `0` | `1` |
| QEMU TCG (`UEFI GOP`) | `gop-fb` | `12857 us` | `5782 us` | `12944 us` | `0` | `24` | `249` | `0` | `0` | `1` |
| VMware Workstation 26.0.1 | `gop-fb` | `3176 us` | `1225 us` | `3130 us` | `0` | `21` | `240` | `0` | `0` | `1` |

### Cobertura das 8 vistas visuais (`01-arquivos` .. `08-dock`)

Capturas verificadas em `build/ci/compositor-v2/screenshots/{qemu-virtio,qemu-gop,vmware}/`:

1. `01-arquivos.png` — Área de trabalho `Igarapé`, Barra Global, Dock flutuante e `File Manager` arredondado/nítido após clique direito e seleção de item.
2. `02-controle.png` — Tema escuro `Vazante`, `Media Player` e **Central de Controle** aberta com toggles e sliders de Brilho/Volume exercitados.
3. `03-busca.png` — **CapySearch** com busca `"arq"`, resultado de aplicativo e sugestão integrada para o `CapyAI`.
4. `04-espacos.png` — **Visão de Janelas / Espaços** (`Trabalho`, `Pessoal`, `+`), miniaturas nítidas, ocultação de conteúdo privado (`Conteudo privado`) e atalho `Ver conteineres`.
5. `05-aparencia.png` — Tema `Buriti - Brasil`, pré-visualizações de tema, cores de destaque e seletores de acessibilidade (*Reduzir transparência*, *Reduzir movimento*, *Modo de desempenho máximo*).
6. `06-tarefas.png` — `Task Manager` aba **Containers** com banner de reservas Core/Desktop, colunas `Nome`, `Camada`, `Estado`, `RAM` alinhadas e botões `Ctrl+Alt+Esc` / `Forcar encerramento`.
7. `07-menu.png` — **Menu Capivara** e cascata **Aplicativos** com placas dos 10 aplicativos nativos.
8. `08-dock.png` — Popover de pré-visualização da **Dock** sobre aplicativo com proteção de conteúdo privado após exercício do menu de contexto por botão direito.

---

## 4. Não-regressão SMP Multicore e Anti-Travamento (Etapa 14 preservada)

| Gate | Ambiente | Resultado observado |
|---|---|---|
| `smoke_smp_http.py qemu` | QEMU/KVM (`4` vCPUs) | `51` trabalhos (`34` migrações), `6876` frames de cursor (`max 10170 us`), fatias Ring-3 nos APs `{1: 717, 2: 63, 3: 101}` |
| `smoke-x64-vmware-smp-stress` | VMware Workstation (`4` vCPUs) | `51` trabalhos (`32` migrações), `paint = 10268 us` (`< 16 ms`), `7155` frames de cursor (`max 4497 us`, `over-budget = 0`), fatias Ring-3 APs `{1: 796, 2: 68, 3: 53}` |
| `smoke-x64-qemu-antifreeze-container` | QEMU/KVM (`4` vCPUs) | Core/Desktop/OOM protegidos, `[HUNG]` detectado, `force-kill = 302 us` (`0` vazamentos), `cursor = 6033 us` (`1122` frames), `paint = 2620 us`, `ap_slices = 1205` |
| `smoke-x64-vmware-antifreeze-container` | VMware Workstation (`4` vCPUs) | Core/Desktop/OOM protegidos, `[HUNG]` detectado, `force-kill = 426 us` (`0` vazamentos), `cursor = 6172 us` (`1258` frames), `paint = 2539 us`, `ap_slices = 1249` |

*(Verificado `vmrun -T ws list` = `Total running VMs: 0` após toda a bateria.)*
