# Etapa 12B — Imagens Ricas, `<video>` Nativo e CapyJS Expandido (2026-12-10)

## Evolução entregue (`CapyCodecs v0.2.0` + `CapyBrowser v0.8.0` + `CapyOS 0.15.0+20261210`)

- **`CapyCodecs v0.2.0` (`https://github.com/henriquefarisco/CapyCodecs/releases/tag/v0.2.0`):**
  - Decoder freestanding GIF87a/89a (`CAPY_IMAGE_FORMAT_GIF`, LZW + entrelaçamento + transparência em `src/image/gif_decode.c`).
  - Surface `capy-codec-video v1` (`src/video/capy_video.h`, `video_decode.c`) suportando `Y4M` (YUV420p→ARGB32 inteiro BT.601), `AVI-MJPEG`, `MJPEG` sequencial e `GIF` animado.
- **`CapyBrowser v0.8.0` (`https://github.com/henriquefarisco/CapyBrowser/releases/tag/v0.8.0`):**
  - Nó aditivo `CAPY_DL_VIDEO` (`poster`, `media_flags`, `dom_node`, resolução `<video src>` / `<source src>`), preservação de URIs inline `data:image/` e fallback `data-src` em `<img>`, além de dimensionamento por atributos `width`/`height` explícitos sem alterar caixas de fluxo estático pré-existentes.
  - Extração aditiva de cor de fundo em declarações shorthand CSS `background:`.
  - Expansão da bridge `capy-js-dom-bridge v1` com `document.querySelector`, `document.createElement` (allow-list estrita de tags seguras, mantendo `script`/`iframe`/etc. bloqueados fail-closed), `elem.appendChild`, `.className`, `.src`, string `.length`, e `<video>.play()` / `.pause()` / `.paused`.
- **`CapyOS 0.15.0+20261210` (`userland/bin/capybrowse/` & `userland/bin/capygfx/`):**
  - `browser_image`: arena `.bss` ampliada para `4 MiB` (`1024x1024`), suporte a GIF + decodificação Base64 inline `capyos_image_decode_data_uri`.
  - `browser_video`: adaptador freestanding `.bss` (`4 MiB`, até `720x576`) sobre `capy-codec-video v1`.
  - `browser_render_pixel`: rasterização de `CAPY_DL_VIDEO` com quadro decodificado, fallback de `poster`, barra de controles `[PLAY]`/`[PAUSE]` e progresso de quadros.
  - `browser_media`: remoção do gating exclusivo de smoke para CSS externo, cache `.bss` para até 12 imagens (`256 KiB` cada) + 2 streams `<video>` (`1 MiB` cada), prefetch progressivo não-bloqueante por iteração na UI thread, avanço de animação por tick e toggle Play/Pause por clique no player.

## Fronteira arquitetural documentada

Sites ricos estáticos e médios (blogs, portais informativos, galerias GIF/PNG/JPEG/QOI/BMP/ICO, `data:image/`, CSS externo/shorthand, `<video>` em `MJPEG`/`AVI-MJPEG`/`Y4M`/`GIF animado` e interações DOM via `CapyJS`) funcionam nativamente no `capygfx`. Portais comerciais massivos com SPAs React/Wasm/WebSockets ou DRM/streaming pesado (`YouTube`, `Netflix`, codecs proprietários H.264/VP9/AV1, MSE/EME, CSS Grid/Flexbox completo) permanecem dependentes das Etapas 13–15 (`CapyLX` + port de navegador Linux completo).
