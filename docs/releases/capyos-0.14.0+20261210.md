# CapyOS 0.14.0+20261210

Data: `2026-12-10`
Canal: `stable`

## Resumo da release

A versão `0.14.0+20261210` conclui a **Etapa 12 — JS engine sandboxed** integrando `CapyBrowser v0.7.0` com a engine **CapyJS** e o contrato versionado `capy-js-dom-bridge` ABI v1 no pipeline gráfico de Ring-3 (`browser_pipeline` e `capygfx`).

### Principais entregas

- **Engine JS sandboxed (`CapyBrowser v0.7.0`):** interpretador C11 freestanding e determinístico sem alocação de heap ou syscalls diretas (`src/js/`), com entrada aditiva `capy_page_render_with_js` enquanto `capy_page_render` permanece puramente estática.
- **Bridge DOM controlada (`capy-js-dom-bridge` v1):** mutação controlada de `document.title`, `getElementById`, `textContent`/`innerText`, atributos allow-listed (`data-*`, `class`, `href` seguro, etc.) e bloqueio estrito (`CAPY_JS_ERR_SANDBOX`) de tentativas de escape (`eval`, `Function`, `syscall`, `document.cookie`, `__proto__`, `innerHTML`, `on*`, `javascript:`).
- **Budgets determinísticos:** interrupção segura para loops infinitos (`BUDGET_STEPS`), recursão profunda (`BUDGET_DEPTH`), string bombs (`BUDGET_MEMORY`) e limite de mutações DOM (`BUDGET_MUTATIONS`).
- **Validação em hardware virtualizado e host:** suíte host ASan/UBSan (`make test-browser-js-dom`), smoke QEMU (`make smoke-x64-qemu-browser-js-dom`), gate oficial **VMware Workstation 26.0.1** (`make smoke-x64-vmware-browser-js-dom` -> `[smoke] browser-js-dom ready`), suíte completa `make -j8 test` e instalador UEFI validado na ISO final.

## Evidências

- Documento operacional: [etapa12-capyjs-sandbox-20261210.md](../operations/etapa12-capyjs-sandbox-20261210.md)
- Plano mestre: [capyos-master-plan.md](../plans/active/capyos-master-plan.md)
- Matriz de compatibilidade: [compatibility-matrix.md](../reference/integration/compatibility-matrix.md)
