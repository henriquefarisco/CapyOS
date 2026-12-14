# Etapa 15 — `CapyDisplay 2.0` (`capy-compositor-v2`) e Desktop `Águas do Brasil` (`CapyUI`)

Data de aceite: `2026-12-14`  
Branches locais validadas: `CapyOS` (`feat/etapa15-capydisplay2-aguas-do-brasil`) + `CapyUI` (`feat/etapa15-aguas-do-brasil-shell`)  
ABI preservadas: `capy-compositor-v2` (aditivo), `capy-ui-widget v2.22` (`348` contratos), `capy-ui-desktop-session v1`  
Dependências externas até 1.0: **0** (100% autônomo em núcleo e userland; `avx2=0`, zero Linux/Wayland/Mesa/Windows/macOS)

---

## 1. Resumo arquitetural entregue

1. **Motor Gráfico `CapyDisplay 2.0` (`CapyOS/src/gui/core/` + `src/drivers/gpu/`):**
   - `compositor_v2_buffers.c`, `compositor_v2_color.c`, `compositor_v2_effects.c`: compositor retido em camadas com triple-buffer no PMM respeitando as reservas físicas `Tier 0` / `Tier 1`, regiões de dano (*damage tracking*) com equivalência parcial (`A6`), *alpha blending* linearizado, geometria arredondada via SDF analítico, sombras com LUT de atenuação + `comp2_blend_scanline` SSE2, *backdrop blur* multi-resolução cacheado em blocos SSE2/SWAR e degradação automática graciosa quando o orçamento de memória aperta.
   - `compositor_v2_tiles.c`, `compositor_v2_wallpaper.c`: composição por *tiles* distribuída nos APs via `scheduler_work_submit_idle_ap()` sobre pilhas próprias de `64 KiB` no `Tier 1`, mais cache pré-aquecido dos 3 papéis de parede nativos (`Igarapé`, `Vazante`, `Buriti`) decodificados fora do laço de pintura com LUT de brilho.
   - `compositor_render.c`: culling de janelas totalmente ocluídas por superfícies opacas acima no Z-order, limitação adaptativa de pinturas `on_paint()` sujas por quadro no modo `Águas do Brasil` (`<= 3` janelas e teto de `4,5 ms`, com reagendamento imediato via `comp_dirty_append_rect`), exportação do recorte de quadro ativo (`comp2_render_clip`) e sombras seletivas para as janelas de topo.
   - `compositor_assets.c`, `font_proportional.c`, `assets/display/`: atlas binário embarcado (`display_assets.S`) com **Noto Sans** proporcional (SIL OFL 1.1), **48 ícones Line 01** (CC0 1.0) e **18 ponteiros Kenney Cursor Pack 1.1** (CC0 1.0), além de placas coloridas para os 10 aplicativos.
   - `virtio_gpu.c` + caminho UEFI `GOP`: aceleração nativa 2D no QEMU (`virtio-2d`) e escrita otimizada no `gop-fb` (VMware Workstation / QEMU GOP), com fallback SSE2 e `avx2=0` mantido em todo o kernel/compositor.

2. **Desktop `Águas do Brasil` & Aplicativos Atualizados (`CapyUI/src/desktop/` + `src/apps/`):**
   - `aguas_shell.c`, `menubar.c`, `capy_menu.c`, `dock.c`, `dock_preview.c`, `control_center.c`, `capy_search.c`, `workspaces.c`: Barra de Menu Global no topo (menu da aplicação em foco, relógio com cache RTC 1 Hz, badges de rede/som/bateria/Espaços/Busca/Controle), Dock centralizada com placas dos 10 apps, indicadores de foco/execução, menu de contexto por botão direito e popover de pré-visualização com proteção para janelas privadas, **Central de Controle** (Não Perturbe, sliders interativos de Brilho e Volume, player compacto e energia), **CapySearch** integrado ao `CapyAI`, **Espaços / Visão de Janelas** e **Menu Capivara** em cascata.
   - `file_manager_aguas.c`, `settings_aguas.c`, `task_manager_aguas.c`, `media_player.c`: layouts e controles atualizados preservando integralmente os atalhos de emergência da Etapa 14 (`Ctrl+Alt+Esc`, `Ctrl+Alt+F1`), reservas PMM e isolamento por container (`capy-container-v1`).

---

## 2. Verificações de host, contratos, payload e ISO

| Gate / Artefato | Comando | Resultado observado |
|---|---|---|
| Contratos `CapyUI`, lint `-pedantic` & `capypkg` | `make -C CapyUI validate lint-desktop-session CAPYOS_INCLUDE=../CapyOS/include package` | `PASS` (`348` contratos de widget, contratos de logout/media-player/container-monitor, `-std=c11 -Wall -Wextra -Werror -pedantic` sem avisos) |
| Suíte Host `CapyOS` (ASan/UBSan + áudio + layout + versão) | `make -C CapyOS -j8 test audio-selftest layout-audit version-audit` | `PASS` (`test-compositor-v2-effects` A6/A7, `test_widget_damage`, `test_overlay_damage`, `audio-selftest`, `layout-audit --strict` sem avisos; `compositor_render.c` = `891` linhas) |
| Build núcleo mínimo `core-only` | `make -C CapyOS PROFILE=core-only -j8 all64 TOOLCHAIN64=host` | `PASS` (código `0`) |
| Build `full`, orçamento de payload & ISO UEFI | `make -C CapyOS PROFILE=full -j8 all64 TOOLCHAIN64=host && verify-update-payload-budget && iso-uefi manifest64 verify-release-checksums` | `PASS`: `capyos64.bin` = `7.850.312` bytes (`<= 8.388.608`, SHA-256 `af197ff6d617d694eede81129ae37c5c4fac76e82df01406e43d3859d49d43ac`); `CapyOS-Installer-UEFI.iso` = `25.223.168` bytes (SHA-256 `b133a43851775d97aab673540e6ba118f101cec34dca32e627999d65b811e54d`) |

---

## 3. Validação visual e de 60 FPS (`compositor-v2`)

Executado em `make -C CapyOS smoke-x64-qemu-virtio-gpu-effects` (`CAPYOS_QEMU_ACCEL=kvm`, `--gpu both`) e `make -C CapyOS smoke-x64-vmware-compositor-60fps` (4 vCPUs, 1 GiB RAM):

| Ambiente | Backend | `paint_max_us` | `p95_us` | `cursor_max_us` | `dropped` | `blur_hits` | `smp_tiles` | `degradation` | `avx2` | `pass` |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---|
| QEMU/KVM (`virtio-vga`) | `virtio-2d` | `10112 us` | `3807 us` | `10163 us` | `0` | `6` | `141` | `0` | `0` | `1` |
| QEMU/KVM (`UEFI GOP`) | `gop-fb` | `8723 us` | `3044 us` | `8727 us` | `0` | `9` | `84` | `0` | `0` | `1` |
| VMware Workstation 26.0.1 | `gop-fb` | `8680 us` | `3159 us` | `8685 us` | `0` | `6` | `84` | `0` | `0` | `1` |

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
| `smoke-x64-qemu-antifreeze-container` | QEMU/KVM (`4` vCPUs) | Core/Desktop/OOM protegidos, `[HUNG]` detectado, `force-kill = 37 us` (`0` vazamentos), `cursor = 13897 us` (`1148` frames), `paint = 4631 us`, `ap_slices = 1234` |
| `smoke-x64-vmware-antifreeze-container` | VMware Workstation (`4` vCPUs) | Core/Desktop/OOM protegidos, `[HUNG]` detectado, `force-kill = 39 us` (`0` vazamentos), `cursor = 12429 us` (`1239` frames), `paint = 4117 us`, `ap_slices = 1238` |

*(Verificado `vmrun -T ws list` = `Total running VMs: 0` após toda a bateria.)*
