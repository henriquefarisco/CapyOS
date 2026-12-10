# Etapa 12 — CapyJS Sandboxed Engine & Versioned DOM Bridge (2026-12-10)

## Decisão técnica: CapyJS vs QuickJS

Para a Etapa 12 adotou-se a engine **CapyJS** diretamente no repositório irmão desacoplado **`CapyBrowser` (`v0.7.0`)**, em C11 estrito (`-std=c11 -Wall -Wextra -Werror -pedantic`), freestanding (`-ffreestanding -nostdlib`), sem alocação dinâmica de heap (`malloc`) e sem qualquer dependência de syscalls ou headers de OS.

- Motivo da escolha: os componentes portáteis de `CapyBrowser` são compilados diretamente no espaço Ring-3 freestanding do CapyOS (`capygfx` e `capyjs_smoke`), que não possui libc POSIX/`malloc`/`libm`/`setjmp` até a Etapa 13 (`CapyLX`).
- Garantia estrutural de isolamento: os arquivos `CapyBrowser/src/js/*.c` não importam nem mesmo símbolos da `libc` (`nm -u` sobre os objetos `capy_js_*.o` mostra exclusivamente `capy_dom_*` e helpers internos `capy_js_*`).

## Arquitetura implementada

- **`CapyBrowser` `v0.7.0` (`https://github.com/henriquefarisco/CapyBrowser/releases/tag/v0.7.0`):**
  - Helpers aditivos de DOM em `src/html/dom.{h,c}`: `capy_dom_find_by_id`, `capy_dom_get_title`, `capy_dom_set_title`, `capy_dom_get_text`, `capy_dom_set_text`, `capy_dom_set_attr`.
  - Engine `src/js/` (`capy_js.h`, `capy_js_internal.h`, `capy_js_lexer.c`, `capy_js_bridge.c`, `capy_js_vm.c`, `capy_js_eval.c`) com:
    - ABI versionada `CAPY_JS_DOM_BRIDGE_ABI_VERSION == 1` (fail-closed com `CAPY_JS_ERR_ABI_MISMATCH`).
    - Capability bitmask (`READ_TITLE`, `WRITE_TITLE`, `GET_BY_ID`, `READ_TEXT`, `WRITE_TEXT`, `READ_ATTR`, `WRITE_ATTR`, `CONSOLE_LOG`).
    - Bloqueio explícito de identificadores/propriedades hostis (`eval`, `Function`, `syscall`, `process`, `require`, `window`, `globalThis`, `fetch`, `document.cookie`, `__proto__`, `constructor`, `innerHTML`, atributos `on*`, URLs `javascript:`/`vbscript:`/`data:`/`file:`/`blob:`) e `<script src="...">` externos.
    - Budgets determinísticos por página (`max_steps`, `max_call_depth`, `max_dom_mutations`, `max_string_bytes`, `max_scripts`).
  - Entrada aditiva `capy_page_render_with_js` em `src/page/page_render.{h,c}` preservando `capy_page_render` 100% estática.
- **`CapyOS` `0.14.0+20261210`:**
  - Pin atualizado em `tools/scripts/release_siblings.env` (`CAPYBROWSER_REF=v0.7.0`).
  - Objetos `capy_js_*.o` integrados em `CAPYBROWSER_PIPELINE_OBJS`, `browser_pipeline.{h,c}` (`capyos_browser_build_display_list_js`, `capyos_browser_last_title`) e `userland/bin/capygfx/browser_app.c`.
  - Suíte host ASan/UBSan `tests/net/test_browser_js_dom.c` (`make test-browser-js-dom`) + ring-3 `userland/bin/capyjs_smoke/main.c` (`CAPYOS_BROWSER_JS_DOM_SMOKE`).

## Validação executada

- `CapyBrowser`: `make release-check` (`42 checks, 0 failures` em `test_js`, mais toda a suíte core + empacotamento determinístico) e ASan/UBSan em host.
- Auditoria freestanding (`nm -u build/userland/capybrowser-gfx/capy_js_*.o`): zero syscalls ou dependências externas de OS/libc.
- `CapyOS`: `make test-browser-js-dom` (`19/19 checks`), `make test-browser-pipeline` (`25/25`), `make smoke-x64-qemu-browser-js-dom` (`[smoke] browser-js-dom ready`), e gate oficial em **VMware Workstation 26.0.1** (`make smoke-x64-vmware-browser-js-dom` -> `[smoke] browser-js-dom ready`).
