# Browser core — contrato de integração com CapyOS

**Status:** referência ativa de integração cross-repo para o navegador autônomo `CapyOS 1.0` (`CapyBrowser v0.8.0+`, `CapyCodecs v0.2.0+`, `CapyOS 0.16.0+20261213` / Etapa 16B).
**Repositório externo atual:** `CapyBrowser` (com `CapyCodecs` como provedor canônico de decodificação de mídia).
**Referência técnica externa (somente oráculo):** `/home/henrique/src/firefox-ref` (checkout esparso somente leitura fora do workspace; zero acoplamento de build ou runtime com Linux, macOS ou Windows até o `CapyOS 1.0`).

## Separação Estrita de Responsabilidades (OS vs. Padrões Web Genéricos)

1. **`CapyOS` fornece exclusivamente primitivas genéricas de sistema operacional:**
   - isolamento por container `capy-container-v1` (uma aba/origem por container `Tier 2`, cotas de RAM `> 192 MiB`, `max_fds >= 128`, CPU shares);
   - VMM/PMM/`capy_mmap` sob demanda em `VMM_USER_MMAP_BASE` e espaço de usuário expandido até `0x10000000` com lazy PD splitting;
   - carregamento streaming de ELFs em disco a partir de `CapyFS v3` cifrado (`/system/bin/capybrowser.elf`, `/system/share/fonts/noto_sans.bin`, removendo bloat de `embedded_progs.c` e tetos monolíticos de `8/16 MiB`);
   - rede TCP/UDP/DNS, pool HTTP/1.1 keep-alive (`GET`/`POST`/`PUT`/`PATCH`/`DELETE`/`OPTIONS`, chunked, `gzip`/`deflate`), BearSSL TLS (ALPN, session resumption, trust anchors atualizados), jar RFC 6265 persistente/cifrado em `CapyFS v3` e enforcement de CORS/OAuth2;
   - compositor `CapyDisplay 2.0`, eventos de janela/resize/cursor, clipboard (`SYS_CLIPBOARD_GET/SET`), input UTF-8/dead-keys/IME e ring-buffer contínuo de áudio PCM (`SYS_AUDIO_PCM_PLAY`/`SYS_AUDIO_STATUS`).
2. **`CapyBrowser` + `CapyCodecs` fornecem exclusivamente compatibilidade genérica com padrões web:**
   - **Zero código específico de site:** proibidos arquivos, símbolos, User-Agents de apps móveis, URL unwrappers, sintetizadores HTML ou desvios por domínio (ex.: YouTube, Google `gbv=1`, storyboards proprietários).
   - **Integridade anti-bot:** nunca burlar CAPTCHAs ou desafios de segurança; nunca personificar clientes privados proprietários.
   - **Portabilidade pura:** `CapyBrowser/src/` não inclui headers de kernel nem chama syscalls do CapyOS diretamente; toda I/O, alocação/arena, clipboard, IME, rede, cookies, storage por origem e decodificação de mídia entra via callbacks injetados (`host_adapter.h` e bridges versionadas).

## Fronteira Detalhada

O core apartado (`CapyBrowser`) desenvolve de forma portátil e host-testável:

- parser e normalização RFC 3986 de URLs + resolução de origem `(scheme, host, port)`;
- HTML-to-text (`CapyBrowse Text` como fallback diagnóstico e modo texto);
- **tree builder HTML5** (tags implícitas, recuperação de formatação, `<svg>`, `<canvas>`, `<video>`, `<audio>`, `<iframe>`, `<textarea>`, `<select>`, `[contenteditable]`, UTF-8);
- **CSS3 completo + cascade + layout:** combinadores (` `, `>`, `+`, `~`), seletores de atributo e pseudo-classes (`:hover`, `:focus`, `:active`, `:first-child`, `:last-child`, `:nth-child()`, `:not()`, `:checked`, `:disabled`), `@media`, `@font-face`, variáveis `var(--x, fallback)`, `calc()`/`min()`/`max()`/`clamp()`, `rem`/`em`/`%`/`vw`/`vh`/`px`, inline formatting context, **Flexbox**, **Grid**, `table`, `position: relative/absolute/fixed/sticky`, `z-index`, `overflow`, `transform`, `box-shadow`, gradientes, `opacity` e `border-radius`;
- **display-list versionada (`CAPY_DL_VERSION` / `CAPY_DL_PX`):** clip/scroll containers, ordenação `z-index`, paths/transforms SVG, estilos de fonte/peso/itálico/monospace, cursores dinâmicos, destaques de seleção/edição e nós de mídia (`CAPY_DL_VIDEO`);
- **engine `CapyJS 2.0` (ES6+/TS-compat) & Web APIs:** closures, `class`/`extends`/`super`, `Symbol`/iteradores/`for..of`, geradores, `Proxy`/`Reflect`, `WeakMap`/`WeakSet`, `ArrayBuffer`/`TypedArray`/`DataView`, `TextEncoder`/`TextDecoder`, `URL`/`URLSearchParams`, `Promise`/`async`/`await`, eventos capture/target/bubble, `MutationObserver`/`ResizeObserver`/`IntersectionObserver`, `getBoundingClientRect()`, `getComputedStyle()`, `innerHTML`/`outerHTML`/`insertAdjacentHTML`, `Range`/`Selection`, `contentEditable`, `navigator.clipboard`, `fetch()`/`Request`/`Response`/`Headers`/`AbortController`, `FormData`, `XMLHttpRequest`, `WebSocket` hook, `requestAnimationFrame` e `CanvasRenderingContext2D`;
- download orchestration, política de sessão/privacidade e submissão de formulários;
- fixtures determinísticos, golden tests e suítes comparativas contra referência Firefox.

## Superfícies de Contrato (`capy-browser-core` v1 → v2+ & `capy-js-dom-bridge` v1+)

- **`capy-browser-core` v1 (entregue em `0.6.0`–`0.8.0`):**
  - `CapyBrowse Text v1` (`capy_html_to_text`), `URL v1` (`capy_url_*`), pipeline estático/gráfico (`capy_page_render`, `capy_dl` v1 com `RECT`/`IMAGE`/`LINK`/`TEXT`/`CAPY_DL_VIDEO`), `capy_image_request` via `capy-codec-image`, `capy_download_prepare`, `capy_request_identity` e `capy_form_submit`.
- **`capy-js-dom-bridge` v1 (`0.7.0`–`0.8.0`):**
  - `capy_page_render_with_js` com capability bitmask, budgets determinísticos e controles DOM/mídia iniciais (`querySelector`, `createElement`, `appendChild`, `className`, `.play()`/`.pause()`/`.paused`).
- **Extensões aditivas `v2+` / `CapyOS 1.0` (Etapa 16B):**
  - **Arenas sob demanda (`capy_mmap`):** substituição de buffers estáticos `.bss` e limites fixos (`CAPY_DOM_*`) por alocador de arena fornecido pelo host, permitindo páginas modernas grandes sem bloat de ELF.
  - **Hooks de Rede, Origem & Autenticação:** callbacks aditivos no `host_adapter` para `fetch()`/XHR/CORS, envio/coleta de cookies via jar RFC 6265 do `CapyOS`, `localStorage`/`sessionStorage` escopados por origem em `CapyFS v3` cifrado e redirecionamentos OAuth2/POST.
  - **Hooks de Edição Produtiva & Plataforma:** callbacks de clipboard (`navigator.clipboard` ↔ `SYS_CLIPBOARD_GET/SET`), UTF-8 IME/dead-keys, `contentEditable` + `Range`/`Selection`, dica de cursor (`pointer`/`text`/`default`) e medição de fonte proporcional (`noto_sans.bin`).
  - **Hooks de Mídia em Streaming (`MediaSource`/Range):** solicitação incremental por `Range` conectada a `CapyCodecs` (`fMP4`/`WebM`, `H.264`/`VP8`/`VP9`/`AAC`/`Opus`/`Vorbis`) e ring-buffer PCM contínuo sem teto de `2 MiB` / `11 s`.

## Segurança & Política de Execução

- `CapyJS` executa sem syscalls diretas; toda capacidade atravessa a bridge versionada com `origin` isolation, guardas contra prototype-pollution e orçamentos cooperativos de passos/memória para nunca travar `Tier 0`/`Tier 1`.
- Cada aba/origem executa em container `capy-container-v1` isolado com cota de RAM/FDs e encerramento instantâneo via `Tier 1`.
- Certificados TLS, HSTS, mixed-content, cookies `HttpOnly`/`Secure`/`SameSite`, e validação CORS pertencem ao adaptador `CapyOS` (fail-closed).
- `User-Agent` padrão identifica o navegador genérico de padrões web sem personificação de apps móveis proprietários.
- `CapyBrowse Text` permanece preservado como modo fallback/diagnóstico.

## Entrega em Disco & Remoção de Tetos de Pacote

- Em produção (`Etapa 16B+`), o binário de navegador (`/system/bin/capybrowser.elf`) e as fontes (`/system/share/fonts/noto_sans.bin`) são provisionados no `CapyFS v3` cifrado com verificação SHA-256 em vez de embutidos no kernel (`capyos64.bin`).
- O antigo teto monolítico de `8 MiB` em `CAPYPKG_PAYLOAD_MAX`, `HTTP_MAX_RESPONSE_SIZE` e `CapyBrowser/tools/release_gate.py` (`MAX_PACKAGE_BYTES`) é levantado para suportar payloads em streaming limitados apenas pela capacidade do filesystem/container.

## Gates de Integração CapyOS

- Unitários/contrato: `make -C CapyBrowser validate test-net release-check`, `make -C CapyCodecs validate`, `make -C CapyOS test test-browser-pipeline test-browser-fetch test-browser-interactive-e2e`.
- Layout & governança: `audit_source_layout.py --strict` (`<= 900` LOC por `.c` em `CapyOS/{src,include,tests,tools,userland}`, `CapyBrowser`, `CapyCodecs`), `audit_version_manifest.py`, `validate_governance.py`.
- Runtime & paridade 1.0 (VM `>= 2048 MiB` RAM): `smoke-x64-qemu-browser-multifetch`, `smoke-x64-qemu-browser-js-dom`, `smoke-x64-qemu-capygfx-real-sites`, `smoke-x64-vmware-browser-graphical`, `smoke-x64-vmware-browser-js-dom`, `smoke-x64-vmware-browser-multifetch`, `smoke-x64-vmware-antifreeze-container` e suíte comparativa Firefox vs. CapyBrowser (Acid Web Test, buscadores com imagens, vídeo streaming `> 11 s`, SPAs, fluxo OAuth/cookies/CORS e edição rica estilo Office online).
