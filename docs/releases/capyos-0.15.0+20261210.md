# CapyOS 0.15.0+20261210

Data: `2026-12-10`
Canal: `stable`

## Resumo da release

A versão `0.15.0+20261210` consolida o suporte nativo do navegador gráfico (`capygfx`) a sites com CSS externo, imagens modernas e reprodução de vídeo `<video>`, atualizando os repositórios irmãos para `CapyCodecs v0.2.0` e `CapyBrowser v0.8.0`.

### Principais entregas

- **Imagens completas até `1024x1024` + `data:image/`:** suporte nativo em produção a PNG, JPEG, BMP, QOI, ICO, **GIF** (`gif_decode.c`) e URIs inline `data:image/<tipo>;base64,...`, com busca progressiva de CSS externo e sub-recursos sem travar a thread de interface.
- **Reprodução nativa `<video>`:** suporte freestanding a streams `MJPEG`, `AVI-MJPEG`, `Y4M` e `GIF animado` através de `capy-codec-video v1` (`browser_video`), nós `CAPY_DL_VIDEO` com `poster`, barra `[PLAY]`/`[PAUSE]`, avanço de quadros e controle por clique ou via CapyJS.
- **CapyJS DOM e Mídia expandidos:** `document.querySelector`, `document.createElement` (allow-list estrita), `appendChild`, `.className`, `.src`, string `.length`, `<video>.play()`, `.pause()` e `.paused` sob política capability-gated fail-closed.
- **Validação ponta a ponta:** suíte `make -j8 test` (incluindo `test-browser-media`, `test-browser-js-dom` e `test-browser-pipeline`), smoke QEMU (`make smoke-x64-qemu-browser-js-dom`) e **VMware Workstation 26.0.1** ao vivo (`[smoke] browser-media ready` + `[smoke] browser-js-dom ready` + regressão completa do instalador UEFI).

## Evidências

- Documento operacional: [etapa12b-browser-rich-media-video-20261210.md](../operations/etapa12b-browser-rich-media-video-20261210.md)
- Plano mestre: [capyos-master-plan.md](../plans/active/capyos-master-plan.md)
- Matriz de compatibilidade: [compatibility-matrix.md](../reference/integration/compatibility-matrix.md)
