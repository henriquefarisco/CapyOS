# CapyOS 0.16.2+20261228

Data: `2026-12-28`
Canal: `stable` (pré-1.0 — todos os pacotes, desktop, visual, aplicativos, navegador, codecs e SDK seguem abaixo de `1.0`)

## Resumo da release

A build `0.16.2+20261228` entrega a troca dinâmica de papel de parede (presets e imagem personalizada do VFS), o endurecimento do encerramento de aplicativos ring-3 sem persistência em Tarefas/Contêineres, o ajuste visual do menu de contexto **Águas do Brasil** (`248 px`, sem truncamento) e consolida as rodadas **Wave 1–16b** da Etapa 16B no núcleo, navegador (`CapyBrowser v0.8.3`) e codecs (`CapyCodecs v0.2.3`).

### Pins coordenados

- `CapyUI`: `v0.29.1-alpha` (ABIs `capy-ui-widget v2.22` e `capy-ui-desktop-session v1`)
- `CapyBrowser`: `v0.8.3` (`0.8.3-alpha`, genérico por padrões web, com build desktop portátil Linux/CMake/CPack)
- `CapyCodecs`: `v0.2.3` (imagem incl. WebP animado, áudio WAV/Ogg-Vorbis/FLAC/WebM-Vorbis, vídeo H.264/AAC/VP8/fMP4, VP9 Perfis 0–3 e AV1 Fase 1–2 fora do kernel)
- `CapyLang`: `v0.2.0` (`capy-lang-host v1`)
- `CapyBenchmark`: `v0.0.13` (`capy-benchmark-report v1`)
- `CapyAgent`: `v0.1.0` (`capy-agent-component-index v2`)
- `CapyAI`: `v0.3.1` (`capy-ai-core v0`)

### Principais entregas

- **Troca de papel de parede (`compositor_v2_wallpaper.c`, `settings_aguas.c`, `desktop_icons_context.c`, `file_manager_dnd.c`):** suporte aos presets `Igarapé`, `Vazante` e `Buriti` e a imagens personalizadas PNG/JPEG/BMP armazenadas no VFS (validação fail-closed contra caminho relativo, traversal `..`, caracteres de controle e arquivo corrompido/ausente), além de atalhos nos menus de contexto da Área de Trabalho (**Alterar papel de parede...**) e do Gerenciador de Arquivos (**Definir como papel de parede**).
- **Encerramento limpo de aplicativos e contêineres (`process.c`, `desktop_runtime.c`):** desanexo imediato do contêiner em `process_exit()`/`process_kill()` e colheita de órfãos no loop do desktop (`process_reap_orphans()`), validados pelo novo teste de 10 ciclos em `test_process_destroy.c` e por regressão ao vivo no QEMU com 3 ciclos × 10 aplicativos (`30` aberturas e fechamentos).
- **Menu de contexto e acabamento visual:** ampliação de `CM_AGUAS_WIDTH` para `248 px` (exibindo `"Alterar papel de parede..."` e `"Definir como papel de parede"` sem truncamento), espaçamento refinado do botão **Escolher imagem...** em Aparência e selo atualizado `0.8.3-alpha` na página inicial do Navegador Capy.
- **Núcleo e plataforma (Etapa 16B — Wave 16/16b):** ativação verificada ao vivo de `CAPY_CAP_AUDIO_STREAM_PCM` (bit `13`, `48 kHz` contínuo), syscalls `SYS_SHM_CTL=70` / `SYS_IPC_CTL=71`, resolução DNS `AAAA` em `syscall_net.c` (`CAPY_DNS_FLAG_AAAA`), protótipos built-in ECMA-262 e `Function.prototype.{call,apply,bind}` no `CapyJS 2.0`, alinhamento vertical `lpx_valign_line()` e DevTools (`Console`/`Errors`/`Network`/`Clear`/`Ctrl+Shift+J`) no `CapyBrowser v0.8.3`, e `VP9 Perfis 0–3` / `WebP animado` / `AV1 Fase 1–2` no `CapyCodecs v0.2.3` (`0 B` no kernel).
- **Testes corrigidos:** inclusão de `bmp_decode.c` em `test-compositor-v2-effects`, stubs `net_stack_dns_resolve_aaaa` / `net_stack_set_yield_hook` em `test_syscall_net_init.c` e atualização de `test_capylibc_tls.c` para cobrir todos os `8` slots gerenciados (`CAPY_TLS_CONTEXT_SLOT_COUNT`).

## Validação

- Host: `CapyCodecs validate` + ASan/UBSan, `CapyBrowser validate` + `release-check` + `test-desktop` + CTest/CPack, `CapyUI validate` (`348/348`) + `lint-desktop-session`, `CapyOS release-check TOOLCHAIN64=elf` + `sdk-check` + `layout-audit --strict` + `version-audit` + `unit_tests`.
- Hypervisors: regressão interativa QEMU (`1280×800`, `4 vCPUs`, `2048 MiB`, UEFI, E1000, HDA), `3× QEMU` e `3× VMware Workstation` descartável (`0` falhas).
- Assinatura Ed25519 de produção permanece sob custódia offline do mantenedor.
