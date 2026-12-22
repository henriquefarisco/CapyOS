# Etapa 16B — Plano de execução do navegador nativo

**Proposta de execução.** Este caderno detalha a seção 19B do [plano mestre](active/capyos-master-plan.md). A sequência oficial e o estado das entregas continuam em [STATUS](STATUS.md). Nenhuma caixa assinala trabalho já entregue. Os IDs deste caderno servem para rastrear entregas e testes dentro da etapa.

**Resultado para o usuário.** Abrir o navegador instalado em disco, pesquisar com imagens, autenticar-se, editar e salvar um documento, reproduzir mídia longa e baixar um arquivo enquanto o desktop continua responsivo. Uma aba com falha deve poder ser encerrada sem interromper o áudio, a entrada de texto ou as demais abas.

[Sequência](#sequência-de-entrega) · [Estado inicial](#estado-inicial) · [Plataforma](#plataforma-nativa) · [Páginas](#páginas-e-documentos) · [Concorrência](#concorrência-e-ipc) · [Rede](#rede-e-sessões) · [Processos e mídia](#processos-e-mídia) · [Extensões](#extensões-de-escopo) · [Aceite](#aceite-integrado) · [Comandos](#validação-reproduzível)

## Sequência de entrega

A ordem recomendada é **P00 → P01 → … → P20**. Cada item produz uma demonstração verificável. Dependências técnicas estão na tabela para permitir testes isolados. A ordem intercala a evolução do sistema com entregas visíveis. Fontes, HTML e CSS podem ser exercitados em host sem esperar um JIT ou uma GPU 3D. O primeiro binário pode continuar estático. O navegador deve funcionar com o interpretador, a composição por CPU e HTTP/1.1 durante a migração.

| Ordem | Entrega demonstrável | Depende de | Responsável principal |
|---|---|---|---|
| [P00](#p00--base-reproduzível-e-riscos-de-integração) | Base de comparação congelada e inventário de limites | Estado local | Integração |
| [P01](#p01--contratos-nativos-e-compatibilidade) | ABI compatível e testes de contrato | P00 | CapyOS e SDK |
| [P02](#p02--mapeamentos-permissões-e-expansão-da-área-baixa) | Espaço virtual e permissões seguras | P01 | CapyOS |
| [P03](#p03--elf-em-streaming-e-execução-transacional) | Execução ELF em disco com argumentos | P02 | CapyOS |
| [P04](#p04--distribuição-pelo-capyfs-e-recuperação) | Instalação, atualização e retorno ao slot anterior | P03 | CapyOS e empacotamento |
| [P05](#p05--runtime-freestanding-vfs-e-cotas) | Runtime C, descritores e cotas elásticas | P01–P04 | CapyOS |
| [P06](#p06--tipografia-unicode-e-carregamento-de-fontes) | Texto legível, selecionável e medido uma só vez | P04–P05 | CapyBrowser e CapyOS |
| [P07](#p07--html5-dom-e-controles) | Árvore HTML e controles com estado real | P05–P06 | CapyBrowser |
| [P08](#p08--css-seletores-e-valores-computados) | Cascata e estilo computado vivos | P07 | CapyBrowser |
| [P09](#p09--geometria-pintura-e-interação) | Geometria, pintura e interação coerentes | P06–P08 | CapyBrowser e CapyOS |
| [P10](#p10--threads-futex-e-ciclo-de-vida-de-tarefas) | Threads, armazenamento por thread, futex e espera bloqueante | P02, P05 | CapyOS |
| [P11](#p11--memória-compartilhada-e-ipc) | Memória compartilhada e canais revogáveis | P05, P10 | CapyOS |
| [P12](#p12--multiplexação-tcp-e-ipv6) | I/O não bloqueante e sockets escaláveis | P05, P10 | CapyOS |
| [P13](#p13--transporte-descompressão-e-carregamento-paralelo) | Transporte seguro e recursos concorrentes | P12 | CapyOS |
| [P14](#p14--fetch-xhr-autenticação-e-downloads) | Fetch, XHR, sessões, formulários e downloads | P07, P12–P13 | CapyBrowser e CapyOS |
| [P15](#p15--capyjs-módulos-e-apis-dinâmicas) | JavaScript, módulos e componentes conectados ao DOM | P08–P09, P14 | CapyBrowser |
| [P16](#p16--processos-isolamento-de-origem-e-armazenamento) | Abas isoladas, rede mediada e armazenamento por origem | P03, P10–P15 | CapyOS e CapyBrowser |
| [P17](#p17--serviços-de-desktop-e-edição-real) | Entrada internacional e documentos editáveis | P06–P09, P15–P16 | CapyUI, CapyOS e CapyBrowser |
| [P18](#p18--superfícies-de-janela-e-áudio-contínuo) | Superfícies compartilhadas e PCM contínuo | P09, P11–P12, P16 | CapyOS |
| [P19](#p19--player-mse-e-cobertura-de-formatos) | Mídia longa, MSE e codecs | P13–P16, P18 | CapyCodecs e integradores |
| [P20](#p20--roteiro-de-demonstração-e-decisão) | Aceite reproduzível em dois hipervisores | P00–P19 | Integração |

**Leitura dos critérios.** São compromissos da proposta completa todos os itens P00–P20 e o acompanhamento de X01–X06. O aceite oficial vem do plano mestre. Os alvos complementares, como IPv6, TLS 1.3, HTTP/2, Brotli, bytecode e IndexedDB, têm critérios técnicos próprios neste documento. Identificar separadamente o que já é exigido pelo mestre e o que é meta adicional do pedido. Uma limitação de um complemento não justifica retirar uma alternativa estável nem anunciar uma capacidade ausente.

**Como executar cada item**

1. Ler contrato, verificar o estado local e escolher a primeira caixa pendente. Registrar a hipótese, o consumidor e o resultado esperado antes de alterar código.
2. Reproduzir o problema com um caso mínimo. Para recurso ausente, registrar a resposta de indisponibilidade atual. Para regressão, preservar a entrada que falha.
3. Fazer uma alteração coerente no produtor. Se mudar ABI, adaptar e recompilar os consumidores, testar combinações de versões e manter um caminho de retorno. Cada caixa pode exigir vários commits.
4. Executar o teste positivo, o de erro e o de ciclo de vida. Rodar os comandos aplicáveis da seção de validação. Uma medição sem referência é apenas uma amostra.
5. Preencher a ficha de entrega, repetir os testes invalidados e avançar somente com o aceite da fase. Em bloqueio, registrar o último ponto verificável e o menor próximo passo. Não declarar concluída uma função que só retorna sucesso.

**Marcos para revisão** — após P05, abrir pelo disco e recuperar uma atualização interrompida. Após P09, comparar a página estática de referência. Após P14, manter entrada responsiva durante login e download. Após P17, demonstrar isolamento e edição persistente. Após P19, demonstrar som e vídeo contínuos. P20 consolida a prova de integração.

## Estado inicial

Leitura local de referência em `CapyOS@377801c`, `CapyBrowser@3aae6cf`, `CapyCodecs@657da55` e `CapyUI@03cbf78`. Esses hashes identificam o que foi consultado para planejar. Não fixam dependências, resultados de teste ou versões de release. Atualizar o inventário em P00. A árvore já contém trabalho em scripts, `noscript`, edição, cookies, CORS e fMP4. Reproduzir as lacunas antes de reimplementar.

Os caminhos começam na raiz que contém os repositórios irmãos. Nas fichas, **SO** indica `CapyOS/`, **Web** indica `CapyBrowser/`, **Codec** indica `CapyCodecs/` e **UI** indica `CapyUI/`. **Gfx** abrevia `CapyOS/userland/bin/capygfx/` e **Browse** abrevia `CapyOS/userland/bin/capybrowse/`. Nomes de interfaces novas são propostas até a aprovação do contrato.

| Área | Evidência para localizar a limitação | Consequência para o plano |
|---|---|---|
| Chamadas de sistema | SO `include/kernel/syscall_numbers.h:121` tem 56 entradas. A evidência histórica da Etapa 16 fala em 55. Há `SYS_MMAP`, `SYS_MUNMAP` e `SYS_AUDIO_PCM_PLAY`. | Inventariar números e handlers em conjunto. Reservar um número não implementa a operação. |
| Memória | SO `include/memory/vmm.h:29–33`, `src/memory/vmm.c:59`, `src/kernel/syscall.c:430–460`. Base de userland em `0x00400000`, fronteira baixa em `0x04000000`, mmap em `0x0000200000000000`, 512 MiB por chamada. | A fronteira é a da clonagem baixa de mapeamentos. Não deslocar cegamente o kernel. Testar páginas normais, grandes, lazy e CoW. |
| Execução | SO `src/kernel/elf_loader.c:102,278–301`, `src/kernel/syscall.c:747–760`, `src/kernel/user_init.c:397,468,825`, `userland/lib/capylibc/crt0.S`. O leitor VFS aloca o arquivo inteiro até 128 MiB. | Distinguir leitura de arquivo, execução pelo launcher, entrega em disco e suporte ao linker. Medir cada um. |
| Processos | SO `include/kernel/process.h:9–10,55`, `include/kernel/task.h:8`, `src/kernel/process.c:414–436`. 128 processos, 32 FDs por processo, 64 tarefas globais, uma thread principal e espera com yield. | Aumentar só a cota do contêiner não aumenta a tabela de FDs nem cria tarefas. |
| Orçamentos | SO `src/kernel/container.c:202–224`. Aplicação recebe até 1/4 das páginas de usuário com teto de 49.152 páginas e 32 FDs. Worker recebe até 1/5 com teto de 32.768 páginas e 16 FDs. | Os tetos equivalem a 192 e 128 MiB com páginas de 4 KiB. O montante efetivo pode ser menor. |
| Rede | SO `include/net/tcp.h:29,35`, `include/net/socket.h:25`, `src/kernel/syscall_net.c`, `src/net/services/socket.c`. Oito conexões TCP, transmissão de 16 KiB e 16 sockets globais. | Medir concorrência no sistema inteiro e por origem. Evitar multiplicar buffers residentes pelo máximo teórico. |
| TLS e HTTP | SO `userland/lib/capylibc-tls/capy_tls_backend.c:293` fixa TLS 1.2. `Makefile:1075` desativa AES-NI e SSE2 do BearSSL em userland. `capy_net_http_client.c` usa 12 s e 16 MiB de saída inflada. | Separar negociação, otimização de CPU, limites de expansão e cancelamento. |
| Gráficos e áudio | SO `include/kernel/syscall_gfx_abi.h`, `src/kernel/syscall_gfx_init.c`, `src/kernel/syscall_native.c:16–19,194`. Blit de até 16 × 1.024² pixels e WAV global de até 2 MiB. | A presença de uma syscall PCM não comprova streaming. Declarar em qual fronteira há cópia. |
| Documentos | Web `src/html/dom.h`, `src/html/html_parse.c`. 4 MiB de entrada, 12.288 nós, 16.384 atributos, 2 MiB de strings. `finish_scripts` já posterga scripts. | Testar scripts inteiros e exaustão. Não presumir que o antigo corte de 128 KiB ainda opera. |
| Estilo e fontes | Web `src/css/css_style.h`, `css_style.c`, `src/layout/layout_px.c`. 4.096 regras, 64 correspondências a verificar por nó e 12 colunas Grid. Gfx `browser_font.c` usa 207 glifos e quatro faces bitmap. | Desacoplar o orçamento de memória da cobertura semântica. Medir largura, quebra, pintura e hit-test juntos. |
| Recursos e JS | Browse `browser_resources.h` limita a 24 folhas, 24 scripts e 256 KiB de CSS. Gfx `browser_app_runtime.c:26–29` usa 2 MiB por script externo, arena de 32 MiB, 1.800 ms iniciais e 250.000 passos. | Manter cancelamento e justiça entre abas. Substituir descartes silenciosos por filas e erros observáveis. |
| APIs e mídia | Web `src/js/capy_js2_webapi.c:214,308,453–459`, Gfx `browser_app_rt_storage.c` e `browser_media_internal.h`. Rever headers, DOMParser e estilos estáticos, 32 origens × 128 chaves, 96 imagens de até 4 MiB e 2 vídeos de até 16 MiB. | Provar efeitos, persistência e recuperação. Diferenciar demux, decodificação, apresentação e som audível. |

### Fronteiras e decisões que valem para todas as fases

- **SO e SDK** possuem VMM, processos, VFS, contêineres, I/O, transporte, políticas efetivas de rede e serviços de desktop. O adaptador aplica TLS, HSTS, CSP, cookies, CORS, restrições de rede privada e permissões antes de entregar bytes ao motor.
- **Web** possui semântica de URL, HTML, DOM, CSS, layout, JS, eventos, APIs Web e orquestração de recursos. Usar `src/adapter/host_adapter.h`, `capy-browser-core` e `capy-js-dom-bridge`. Nenhum header do kernel ou syscall direta no core.
- **Codec** possui demux, decodificação e vetores de referência. **UI** possui componentes do desktop e interações do usuário. Gfx integra os adaptadores. Não duplicar um motor no consumidor.
- **Compatibilidade** — consultar [contrato do browser](../reference/integration/browser-core-integration-contract.md), [mídia](../reference/integration/media-codec-integration-contract.md), [widgets](../reference/integration/capyui-widget-integration-contract.md) e [matriz](../reference/integration/compatibility-matrix.md). Documentar versão, tamanho, alinhamento, ownership, ciclo de vida, concorrência, erros e capacidades de cada nova interface. Uma estrutura pública maior requer negociação ou versão distinta.
- **Autonomia** — C11 freestanding no alvo, com assembly apenas nas fronteiras de arquitetura existentes. Sem runtime de outro sistema, libc do host, dependência de serviço externo no boot ou incorporação de código de referência. Bibliotecas candidatas exigem inventário de dependências transitivas, licença, versões, tamanho, atualizações e teste freestanding. Referências externas são oráculos no host.
- **Limites de segurança** — manter `HTTP_MAX_HEADER_VALUE` e `CAPY_HTTP_MAX_HEADER_VALUE` em até 512 B. Usar buffers específicos por requisição para valores maiores permitidos. Pilha ring-3 com orçamento de 64 KiB, medição da cadeia de chamadas e arenas lazy. Sem grandes objetos HTTP automáticos. `aac_decode.c` e `aac_syntax.c` ficam fora de `CAPYOS64_OBJS`.
- **Modularidade** — o plano mestre pede até 900 linhas por `.c` nos três projetos técnicos. Há dívida preexistente, por exemplo Web `css_style.c` e `capy_js2_dom.c` já passam desse valor. Inventariar, modularizar por responsabilidade sob teste, separar a dívida de terceiros e registrar qualquer pendência real. O auditor do SO sozinho não comprova os outros dois.
- **Escopo seguro** — nenhum desvio por domínio, produto, UA, HTML sintético ou bypass. Manter apenas políticas genéricas existentes, inclusive a lista de privacidade. Usar dados fictícios e perfis temporários. Não registrar tokens, corpos privados, cookies ou senhas. Respeitar a governança de segredos, operações e autoria.

## Plataforma nativa

### P00 — Base reproduzível e riscos de integração

- [x] Ler `AGENTS.md`, `governance/PRECEDENCE.md`, regras aplicáveis, plano mestre, status, matrizes e contratos. Inventariar versões, pins, branches, diffs, arquivos locais e perfis disponíveis. Não limpar alterações alheias.
- [x] Executar a referência antes de otimizar. Registrar ocupação do ELF, ISO, heap do kernel, RSS, pilha, CPU, threads, FDs, sockets, tempo de abertura, entrada até pintura e falhas de recursos por página.
- [x] Separar estado observado, requisito oficial e meta de engenharia. Para cada limite, testar abaixo, no limite e acima. Fixar hashes de fixtures, fontes, servidor e ferramentas. Versionar um manifesto de cenários sem dados pessoais.
- [x] **T00** — executar duas vezes a mesma página local com perfil novo. Exigir o mesmo DOM normalizado, status, marcadores funcionais e dimensões da área de conteúdo. Verificar que uma navegação lenta não salva o quadro da página anterior como sucesso.

**Aceite** — medições anteriores à mudança registradas, falhas conhecidas reproduzíveis, comandos e artefatos localizáveis. A primeira entrega é a referência, sem mudança funcional. Divergência de contagem de syscalls, versão, perfil ou pin fica registrada com a fonte que a resolve.

### P01 — Contratos nativos e compatibilidade

- [x] Confrontar SO `include/kernel/syscall_numbers.h`, `src/kernel/syscall.c`, inicializadores específicos, `sdk/`, `userland/include/capylibc/capylibc.h` e `Makefile`. Distinguir números livres, reservados, sem handler e funcionais. Preservar numeração e ABI v1.
- [x] Definir no SDK uma consulta de capacidades, contratos de erro e tamanhos fixos. Para interfaces futuras, prever versão, comprimento, flags desconhecidas, identificador com geração, propriedade, prazo monotônico e cancelamento. Não prometer números antes do inventário.
- [x] **T01** — executar um binário anterior no kernel novo e um cliente novo com a capacidade ausente. Injetar tamanho menor, flags desconhecidas e ponteiro inválido em testes locais do contrato. Verificar erro previsível, estado intacto e fallback quando seguro.

**Aceite** — SDK, wrappers e tabela concordam em todas as entradas. Cliente antigo continua abrindo a janela. Cliente novo detecta funcionalidade indisponível e evita utilizá-la. Registrar matriz produtor × consumidor.

### P02 — Mapeamentos, permissões e expansão da área baixa

- [x] Mapear SO `src/memory/vmm.c`, `pmm.c`, `include/memory/vmm.h`, `src/kernel/syscall.c` e `src/arch/x86_64/smp.c`. Separar módulos antes de exceder o orçamento de linhas. Modelar área reservada, páginas presentes, permissões máximas, referências CoW e cobrança ao contêiner.
- [x] Implementar divisão sob demanda de páginas grandes no espaço do processo. Evoluir a fronteira baixa para `0x10000000` conforme o mestre. Preservar páginas supervisoras, pilha, guardas e região mmap. Validar somas, interseções e alinhamento antes de publicar uma alteração.
- [x] Projetar `SYS_MPROTECT` e wrapper nativo. Aplicar W^X desde mmap e carga ELF, incluindo aliases, regiões compartilhadas e faltas futuras. Definir semântica de `PROT_NONE` e das combinações representáveis em x86-64. Transição de código somente para processo autorizado, com publicação sincronizada e invalidação TLB em todas as CPUs relevantes. Falha parcial deve restaurar o estado anterior.
- [x] **T02** — páginas contíguas e com lacunas, endereços desalinhados, região cruzando 64 MiB, proteção antes do primeiro toque, após fork e após migração de CPU. Verificar RW→RX autorizado, escrita negada em RX, execução negada em RW, RWX negado e rejeição de alias gravável simultâneo. Simular falta de memória na divisão.

**Aceite** — ELF de prova mapeia acima de `0x04000000` em 1 e 4 vCPUs sem expor o kernel. Permissões observadas nos APs coincidem com as do BSP. Refcounts e páginas retornam à base. Até esse aceite e a migração do loader, preservar estritamente o fim de cada `LOAD` gravável do `capygfx.elf` abaixo de `0x04000000`. Documentar a transição do verificador antes de trocar a fronteira. JIT permanece desligado.

### P03 — ELF em streaming e execução transacional

- [x] Em SO `src/kernel/elf_loader.c`, `process.c`, `syscall.c`, `user_init.c` e `userland/lib/capylibc/crt0.S`, criar leitor comum por descritor com leituras parciais e offsets de 64 bits. Carregar primeiro ELF64 estático. Rejeitar explicitamente `PT_INTERP` e `PT_DYNAMIC` sem suporte.
- [x] Validar arquitetura, tabela de segmentos, limites, alinhamento, `filesz ≤ memsz`, sobreposição, entrada executável e permissões. Ler `PT_LOAD` em janelas de 4–64 KiB, zerar BSS e cauda, proteger a imagem antes da ativação. Separar memória temporária do loader das páginas finais e tabelas.
- [x] Copiar e validar caminho, `argc/argv` e ambiente permitido antes de trocar o espaço de endereçamento. Definir pilha inicial e alinhamento SysV, guarda, estado FP, FDs marcados para fechar e comportamento de falha. Usar a mesma rota no launcher e no exec. Manter a imagem antiga utilizável se falhar.
- [x] **T03** — binários de 1, 21 e 80 MiB, arquivo truncado no último bloco, segmento inválido, BSS, argumentos UTF-8 e vazios, memória insuficiente no meio e falha do VFS. Abrir e fechar 100 vezes. Comparar pico temporário para arquivos de tamanhos diferentes com a mesma quantidade de segmentos.

**Aceite** — aplicação maior que 20 MiB executa do VFS, recebe argumentos e retorna o código esperado. Nenhum `kmalloc(fsize)`. Memória temporária de transferência limitada pela janela, sem crescimento proporcional ao arquivo. Nenhum FD, mapeamento ou processo órfão após as falhas.

### P04 — Distribuição pelo CapyFS e recuperação

- [x] Usar SO `Makefile`, `src/kernel/embedded_progs.c`, `src/services/capypkg/`, `src/services/update_agent.c`, `update_payload_cache.c`, `src/boot/uefi_loader/`, `src/arch/x86_64/storage_runtime.c` e Web `tools/release_gate.py`. Inventariar o que outras aplicações ainda consomem de `capygfx` antes de retirar o blob.
- [x] Instalar `/system/bin/capybrowser.elf`, `/system/share/fonts/noto_sans.bin` e recursos no volume cifrado via consumidor oficial de capypkg. Dimensionar imagem EFI e staging pelo conteúdo. Validar assinatura, versão, hashes incrementais, integridade de cada parte e conjunto completo antes de ativar. Manter utilitários mínimos de recuperação.
- [x] Suportar retomada validada, atualização atômica de binário e ativos, rollback A/B e recuperação de falta de espaço. Impedir fallback silencioso para um blob normal se a cópia em disco falhar na verificação.
- [x] **T04** — instalação limpa, upgrade de imagem anterior, mídia sem espaço, arquivo ausente, hash incorreto, falha antes e depois da troca de slot. Usar pacote sintético maior que 128 MiB e, com espaço, um de 1 GiB em disco descartável. Medir pico de RAM, boot e tamanho do kernel.

**Aceite** — o processo registra a origem do executável e dos ativos em disco. Kernel sem cópia redundante do navegador. Interrupção deixa inicializável apenas o conjunto íntegro anterior ou novo. Provar boot UEFI independente em QEMU e VMware. A migração não impõe um novo teto arbitrário à ISO.

### P05 — Runtime freestanding, VFS e cotas

- [x] Especificar subconjunto C necessário ao navegador em SO `userland/include/string.h`, `userland/include/capylibc/`, `userland/lib/capylibc/` e SDK. Implementar alocação alinhada, calloc com overflow verificado, realloc sem perda do bloco original, libm mínima, conversões e I/O sobre FDs nativos. Manter arenas especializadas e adaptadores de alocação. Auditar símbolos indefinidos e flags de ponto flutuante.
- [x] Completar `dup`, `dup2`, `rename`, diretório corrente por processo e operações `ioctl` explicitamente permitidas. Distinguir descritor de objeto aberto, compartilhar offset corretamente, respeitar direitos e fechamento no exec. Definir erros de quota e disco.
- [x] Em SO `include/kernel/process.h`, `task.h`, `src/kernel/container.c`, `container_oom.c` e `src/memory/pmm.c`, dimensionar tabelas e cotas em conjunto. Propor limite suave adaptativo e limite rígido por família de processos, calculados após reservas Core/Desktop. Cobrar páginas residentes, memória compartilhada, caches, sockets e FDs. Descartar cache e suspender abas de fundo antes de OOM seletivo.
- [x] **T05** — validar falha de alocação, alias de FDs, dup2 no mesmo FD, rename interrompido e cwd após fork. Em 2 e 4 GiB testar aplicação acima de 192 MiB e pelo menos 128 FDs quando admitida. Em 1 GiB forçar pressão, tentar nova aba e encerrar o maior consumidor.

**Aceite** — cota concedida é utilizável de ponta a ponta. Recusa é explícita e não consome a reserva dos tiers 0/1. Desktop permanece operável e o encerramento devolve os recursos. Registrar a soma por família para impedir que abrir processos multiplique indefinidamente o orçamento. Decisão sobre linker e C++ em X01.

## Páginas e documentos

### P06 — Tipografia, Unicode e carregamento de fontes

- [x] Separar seleção da família, shaping, métricas, rasterização e cache. Definir no Web `src/adapter/host_adapter.h` uma sequência de glifos com clusters de texto, avanços, offsets, baseline e direção. Layout, seleção, Canvas e pintura devem consumir as mesmas métricas.
- [x] Avaliar FreeType e HarfBuzz como referências e candidatos condicionados ao build freestanding. Manter uma implementação compatível com C11 no alvo. Se uma dependência exigir runtime C++ ou APIs indisponíveis, registrar a decisão em X01 e usar uma alternativa compatível. Não presumir que uma biblioteca instalada no host pode embarcar.
- [x] Conectar Gfx `browser_font.c`, `browser_font_blob.S`, `browser_render_px.c`, Web `src/layout/layout_px_inline.c` e SO `tools/scripts/prepare_display_assets.py`. Suportar família, tamanho fracionário, peso, itálico real, fallback por escrita, bidi, marcas combinantes, CJK, símbolos e emoji. Preservar o bitmap de recuperação.
- [x] Carregar TTF/WOFF2 de teste pelo adaptador. Integrar seleção por `@font-face`, CORS, CSP, `font-display`, invalidação da geometria quando a fonte chega e orçamento do atlas em P08 e P14. Validar fontes truncadas sem impedir o texto alternativo.
- [x] **T06** — comparar PT-BR composto e decomposto, “ação → café”, árabe RTL, CJK, emoji com sequência, ligaduras, zoom de 100/125/200% e fonte que chega tarde. Pôr o cursor em ambos os lados de um cluster e testar seleção.

**Aceite** — nenhum caractere do corpus com fonte disponível desaparece, inclusive `&rarr;`. Um caractere sem cobertura tem substituto identificável. Com a mesma fonte e tamanho, exigir a mesma quebra nos casos determinísticos e diferença de largura de linha de até 1 px CSS nos casos selecionados. Cache pode ser descartado e reconstruído. Reabrir T06 na integração da rede.

### P07 — HTML5, DOM e controles

- [x] Evoluir Web `src/text/html_tokenizer.c`, `src/html/html_parse.c`, `dom.h`, `dom.c`, `src/forms/forms.c` e `src/js/capy_js2_webapi.c`. Separar tokenização incremental, modos de inserção, elementos abertos, formatação ativa, tags implícitas, recuperação de formatação mal aninhada, tabelas e namespaces SVG. Usar o [algoritmo HTML](https://html.spec.whatwg.org/multipage/parsing.html) como referência.
- [x] Usar páginas de arena sob demanda com identificadores estáveis e contabilidade. Separar fontes de script e dados de hidratação da arena visível, mantendo o conteúdo consultável. Respeitar tipo, ordem, estado inerte, CSP e ciclo de vida. Garantir que falta de memória nunca execute prefixo incompleto.
- [x] Fazer `DOMParser.parseFromString` produzir um documento separado e consultável, com scripts inertes. Compartilhar o parser de fragmentos com `innerHTML`. Distinguir `noscript` com e sem scripting, `template`, `textarea`, `title` e meta refresh efetivo.
- [x] Implementar estado e submissão de `select/option`, checkbox, radio, botão, `textarea`, campos desabilitados, labels, validação e foco. Compartilhar serialização entre tecla Enter e clique em Gfx `browser_ui_forms.c` e `browser_app_input.c`. Retomar arquivo em P17 e frames em P16.
- [x] **T07** — comparar árvore normalizada de HTML malformado, tabela sem `tbody`, texto fora de célula e fragmento SVG. Partir UTF-8, entidade e fim de tag entre blocos. Testar 128 KiB + 1, 512 KiB + 1, script de 1 MiB, documento de 5 MiB, 15 mil nós e 20 mil atributos. Verificar um marcador após o último bloco e o corpo exato do formulário com acentos, espaços, `&` e `=`.

**Aceite** — árvore, ordem de execução e bytes enviados equivalentes ao oráculo nas fixtures selecionadas. Um script válido executa uma vez. Conteúdo inerte não inicia rede ou navegação. Sob orçamento suficiente, as entradas acima dos tetos antigos chegam ao fim. Sob quota insuficiente há diagnóstico e recuperação, sem truncamento silencioso.

### P08 — CSS, seletores e valores computados

- [x] Revisar Web `src/css/css_parse.c`, `cascade.c`, `css_style.c`, `css_style_match.c` e `src/js/capy_js2_webapi.c`. Definir um caminho de estilo computado consumido pelo layout e por `getComputedStyle`. Preservar seletores, ordem, origem, importância, especificidade, camadas e herança segundo [CSS Cascade](https://www.w3.org/TR/css-cascade-5/).
- [x] Resolver variáveis por elemento, ciclos, herança e fallback. Cobrir combinadores, atributos, `:is()`, `:where()`, `:has()`, `:not()`, `:nth-of-type()`, `:nth-child()`, foco, hover, active, checked, disabled e conteúdo gerado por `::before/::after`. Medir o custo de invalidar ancestrais e irmãos.
- [x] Processar `@import` sem ciclos, `@layer`, `@supports`, `@media` com largura e preferência de cor, [fontes CSS](https://www.w3.org/TR/css-fonts-4/) e `@keyframes`. Suportar cores nomeadas, `currentColor`, comprimentos relativos e `calc/min/max/clamp`. Ampliar índices de regras dinamicamente.
- [x] **T08** — duas subárvores herdam valores distintos de `--cor`, uma redefine o valor e uma contém ciclo. Alterar classe pelo JS e consultar o estilo antes e depois. Usar folha com 4.097 regras e um alvo com 65 correspondências cujo vencedor é o último. Alternar tema e dimensões sem recarregar.

**Aceite** — comparar propriedades computadas normalizadas e retângulos com o Firefox. Exigir valores corretos mesmo após mutações e em pseudo-elementos. Medir nós invalidados e proibir descarte da regra vencedora por limite fixo. Confirmar que fragmentos de CSS não suportados não invalidam a folha inteira.

### P09 — Geometria, pintura e interação

- [x] Em Web `src/layout/layout_px.c`, `layout_px_inline.c`, `layout_px.h` e Gfx `browser_render_px.c`, `browser_svg.c`, `browser_app_runtime.c`, unificar caixas, unidades, baseline, direção, quebra, margens automáticas e dimensões intrínsecas de imagens, vídeo, Canvas, SVG e controles.
- [x] Implementar tabelas de largura intrínseca com spans, Flexbox com quebra e distribuição, Grid com faixas implícitas, mais de 12 colunas, minmax e gaps. Cobrir posicionamento relativo, absoluto, fixo e sticky, contextos de empilhamento e `overflow` em altura automática ou percentual.
- [x] Compartilhar transformação e clip entre pintura e hit-test. Incluir gradientes, sombras, raio, opacidade, filtros, transformações e animações com relógio monotônico. Invalidar as áreas antiga e nova de cada mudança. Respeitar redução de movimento.
- [x] **T09** — página local com tabela centralizada, botão `nowrap`, formulário, ícones SVG, imagem de fundo tardia, 13 colunas, 65 itens flex, sticky e dois clips aninhados. Rolar, redimensionar e clicar em elementos sobrepostos. Repetir com zoom e 84 níveis de aninhamento.

**Aceite** — caixas críticas dentro da tolerância geométrica, botão sem quebra indevida, imagem visível, zero pixels fora do clip de teste. Clique alcança o mesmo controle que foi pintado. Comparar repintura parcial com uma repintura integral do mesmo estado e registrar divergências. Sem estouro de pilha ou quadro velho apresentado como página nova.

## Concorrência e IPC

### P10 — Threads, futex e ciclo de vida de tarefas

- [ ] Em SO `include/kernel/process.h`, `task.h`, `src/kernel/process.c`, `task.c`, `scheduler.c` e `src/arch/x86_64/smp.c`, separar PID de TID. Compartilhar espaço de endereçamento, FDs e direitos. Individualizar pilha, guarda, contexto, estado FP/SIMD, sinalização e base de armazenamento local por thread. Preservar o uso privilegiado de GS. *(Parcial em P10: PID/TID, `TASK_MAX_COUNT=256`, `fs_base`/`SYS_SET_TLS` e preservação de GS entregues; trampolim SMP de clone ring-3 com pilha/guarda/FP pendente.)*
- [x] Definir criação, saída, join, detach, cancelamento e morte do grupo. Definir semântica de fork/exec multithread antes de habilitá-los. Enquanto ausente, falhar explicitamente em vez de clonar locks ou liberar um espaço em uso.
- [x] Implementar espera por valor e wake com comparação e enfileiramento sincronizados, timeout monotônico, revalidação após despertar e remoção segura em unmap, encerramento e OOM. Fazer `process_wait` dormir até evento. Adaptar `linux_compat` somente como consumidor posterior das primitivas nativas.
- [ ] **T10** — testar 1, 2 e 4 vCPUs, quatro threads com contadores independentes, migração repetida entre CPUs, 10 mil ciclos de acordar antes, durante e após a entrada em espera, timeout, filho já terminado e encerramento do processo com threads bloqueadas. *(Parcial: 10.000 ciclos futex, timeout, unmap cleanup, TID/TLS, fork/exec fail-closed e reap de zombie verdes em host ASan/UBSan+LSan; teste SMP 1/2/4 vCPUs de migração ring-3 pendente junto ao trampolim clone.)*

**Aceite** — zero sinais perdidos, dupla coleta, corrupção de armazenamento local ou tarefas residuais. Espera ociosa sem laço de `task_yield()`. Contadores finais exatos, CPU de espera medida, custos e limites de threads expostos por contêiner.

### P11 — Memória compartilhada e IPC

- [x] Definir objeto do kernel com tamanho validado, dono, geração, referências, permissões de mapear, ler, escrever e transferir. Um mapeamento compartilhado não concede execução. Definir comportamento sob fork, fechamento, revogação e morte do par. Não confundir CoW com compartilhamento gravável.
- [x] Projetar canal de controle versionado e filas limitadas para dados grandes. Passar identificadores, offsets e comprimentos validados. Usar publicação com ordem de memória explícita, crédito, cancelamento e retorno de buffer após consumo. Cobrar páginas físicas uma vez e registrar referências por processo.
- [x] Manter DOM e heap JS privados do renderer. Compartilhar bytes imutáveis de recurso, tiles rasterizados, quadros e PCM somente pelo tempo necessário. Para cópia zero, indicar produtor, consumidor, cópias evitadas e cópias restantes.
- [x] **T11** — dois processos trocam 1.000 buffers com sequência e checksum. Testar consumidor lento, canal cheio, tamanho inválido, handle antigo, acesso sem concessão, unmap simultâneo e morte em cada estado.

**Aceite** — ordem, conteúdo, permissões e contagem de referências corretos. Sem leitura após reciclagem, bloqueio ilimitado ou páginas presas. Alternativa com cópia limitada continua operante onde for segura.

## Rede e sessões

### P12 — Multiplexação, TCP e IPv6

- [x] Em SO `src/kernel/syscall_net.c`, `syscall_net_init.c`, `src/net/services/socket.c`, `src/net/protocols/tcp.c`, `include/net/socket.h`, `tcp.h` e `userland/include/capylibc-net/capy_net.h`, implementar primeiro espera por nível, estilo poll, sobre FDs, pipes, temporizadores e sinalização de cancelamento. Só adotar fila persistente estilo epoll se a medição justificar.
- [x] Implementar connect, accept, send e recv não bloqueantes. Definir estados de prontidão, EOF, erro, progresso parcial, fechamento concorrente e geração do FD. Remover espera ativa da rota ociosa.
- [ ] Passar de pools globais rígidos a alocação sob quota. Distribuir por processo e origem, limitar conexões em abertura, ajustar buffers por tráfego e memória e manter margem para serviços do sistema. Incluir IPv6, rotas, descoberta de vizinho, DNS AAAA, URL com endereço literal e fallback IPv4. *(Parcial em P12: `SOCKET_MAX=64`, `TCP_MAX_CONNECTIONS=64`, `ipv6_addr.{h,c}` com RFC 4291/5952, URL `[::1]:port`, DNS `AAAA` e fallback dual-stack entregues; quotas dinâmicas por origem e NDP/SLAAC/IPv6-over-wire pendentes em P12b.)*
- [ ] **T12** — esperar simultaneamente por pipe, timer e socket. Reutilizar um FD fechado, atrasar DNS, desconectar o par e expirar prazo. Usar servidor controlado com 32 conexões TCP simultâneas e pelo menos 64 sockets no sistema. Repetir com rede IPv4, IPv6 e dupla pilha com uma rota indisponível. *(Parcial: `poll` simultâneo pipe+timer+socket com backoff, `fd_gen`→`CAPY_POLLNVAL`, cancelamento, constantes `SOCKET_MAX=64`/`TCP_MAX_CONNECTIONS=64`, parser IPv6/URL/AAAA e fallback dual-stack verdes em host ASan/UBSan+LSan; teste de carga real com 32 conexões TCP vivas e rede IPv6 de fio pendente em P12b/P20.)*

**Aceite** — eventos entregues ao objeto certo, nenhuma espera ativa em repouso e nenhum bloqueio global por uma conexão lenta. Medir latência, memória por conexão, timeouts, throughput e devolução dos sockets ao fim. Testar saturação deliberada e erro recuperável.

### P13 — Transporte, descompressão e carregamento paralelo

- [ ] Separar DNS, conexão, negociação TLS, envio, cabeçalhos, streaming de corpo, conclusão e cancelamento em estados retomáveis. Adaptar SO `userland/lib/capylibc-net/capy_net_http_client.c`, `capy_net_http_chunked.c`, `capy_net_http_request.c` e `userland/lib/capylibc-tls/capy_tls_{backend,handshake}.c`. Remover dependência de scratch global reutilizado por requisições simultâneas em Browse `browser_fetch.c`. *(Parcial em P13: fila com estados e cancelamento por geração `nav_gen` entregue em `browser_resources.{h,c}`; estado retomável de conexão/TLS + pool paralelo por origem e remoção de `g_bf_wire_resp` pendentes em P13b.)*
- [ ] Entregar primeiro pool HTTP/1.1 keep-alive com limites por origem e isolamento da sessão. Depois integrar ALPN e [HTTP/2](https://www.rfc-editor.org/rfc/rfc9113.html) com HPACK limitado, controle de fluxo, prioridades, cancelamento e GOAWAY. Repetir automaticamente somente operações passíveis de repetição segura. *(Pendente: keep-alive pool e HTTP/2/HPACK não implementados ainda; `Connection: close` mantido por segurança.)*
- [ ] Avaliar backend freestanding mantido para [TLS 1.3](https://www.rfc-editor.org/rfc/rfc8446.html). Exigir cadeia, hostname, relógio, entropia, SNI, ALPN, retomada e política de versões. Preservar TLS 1.2 validado quando permitido. Não rebaixar após falha de certificado. Aceleração AES-NI/SSE2 depende de detecção e preservação de estado por CPU, com caminho escalar e testes de interoperabilidade equivalentes. *(Avaliado: BearSSL em árvore suporta até TLS 1.2 `BR_TLS12` com SNI/X.509/ALPN/retomada e fail-closed sem downgrade; TLS 1.3 requer backend C11 freestanding externo aprovado.)*
- [x] Implementar gzip, deflate, Brotli e zstd incrementais sob orçamento de bytes, tempo e razão de expansão. Anunciar apenas o que decodifica. Em Browse `browser_resources.{h,c}`, usar fila adaptativa, deduplicação, prioridade para CSS e fontes visíveis, scripts conforme ordem do documento, imagens fora da tela por demanda e cancelamento por geração de navegação. *(Gzip/deflate honestos sem anunciar `br`/`zstd`; teto `32 MiB` + guarda de razão `200:1`; fila priorizada CSS→scripts→imagens com dedup e cancelamento `nav_gen`. Brotli/zstd pendentes até inclusão de decoder mantido.)*
- [ ] **T13** — 30 folhas, 30 scripts, CSS maior que 256 KiB, documento comprimido maior que 16 MiB após expansão e host lento em paralelo. Testar certificado inválido, TLS 1.2 e 1.3, ALPN h2 e HTTP/1.1, corpo interrompido, cancelamento de uma stream e navegação A→B durante uma resposta. Comparar requisições e bytes com o servidor. *(Parcial: 32 folhas, 32 scripts, `312.001` B CSS inline, dedup, prioridade, cancelamento `A→B`, razão `200:1` e teto `>16 MiB` verdes em ASan/UBSan+LSan; sobreposição HTTP/2/TLS 1.3 e host lento vivo pendentes em P13b/P20.)*

**Aceite** — todos os recursos elegíveis chegam ou têm erro explícito. Um recurso cancelado não altera B. Nenhum compartilhamento acidental de buffers ou credenciais. Demonstrar sobreposição no servidor, economia de conexões e entrada responsiva. Se um protocolo estiver bloqueado, registrar a subentrega pendente sem anunciar suporte.

### P14 — Fetch, XHR, autenticação e downloads

- [ ] Conectar Web `src/js/capy_js2_dom.c`, `capy_js2_webapi.c`, `src/session/session.c`, `src/download/download.c`, Gfx `browser_app_runtime.c`, `browser_app.c`, Browse `browser_fetch.c`, `browser_navigation.c`, `browser_downloads.c` e SO `src/net/services/http/`. Separar tarefas de rede, resolução de promessas, microtarefas e pintura segundo [Fetch](https://fetch.spec.whatwg.org/) e o [event loop HTML](https://html.spec.whatwg.org/multipage/webappapis.html#event-loops).
- [ ] Entregar Request, Response, Headers e XHR reais, GET/HEAD/POST/PUT/PATCH/DELETE/OPTIONS, FormData, corpos binários, streams com contrapressão, AbortController, progresso e prazos por fase. Preservar cabeçalhos críticos depois do 16º campo. Filtrar headers não expostos e cookies de resposta. Nunca tratar cancelamento como HTTP 200.
- [ ] Revalidar URL, HSTS, mixed content, CSP, rede privada, preflight CORS, credenciais, `Origin`, `Sec-Fetch-*`, política de referrer e cookies em cada salto. Diferenciar origem de site. Preservar `Secure`, `HttpOnly`, `SameSite`, escopo, expiração e modo privado. Verificar formulários e Fetch separadamente em 301/302/303/307/308, inclusive origem distinta.
- [ ] Testar fluxo autorizado em provedor de identidade local com código, PKCE S256, estado e callback registrado. O aplicativo de teste conduz OAuth. O browser oferece navegação, cookies, redirecionamentos, storage e isolamento, sem conhecer o provedor. Usar [RFC 9700](https://www.rfc-editor.org/rfc/rfc9700.html) como referência.
- [x] Downloads com destino escolhido pelo usuário, nome saneado, temporário no mesmo volume, progresso, cancelamento, flush e publicação atômica. Retomar com Range e validador forte conforme [HTTP Semantics](https://www.rfc-editor.org/rfc/rfc9110.html). Se o servidor reiniciar em 200, descartar parcial incompatível. Validar 206, 416, alteração do recurso e falta de espaço. *(Implementado em `browser_downloads.{h,c}`: `.part` + `capy_rename` atômico, `g_bd_resp` fora da pilha ring-3, `browser_downloads_plan_resume()` para 206/ETag forte/200/416 e `browser_downloads_redirect_policy()` 301/302/303 vs 307/308; picker visual de destino e retomada HTTP ativa pendentes em P17/P20.)*
- [ ] **T14** — dois hosts locais e portas distintas. Conferir OPTIONS permitido e negado, origem incompatível, credenciais com curinga, cookie oculto ao JS, header permitido, header proibido, 302 que converte POST em GET e 307/308 que preservam método e corpo na mesma origem. Testar ausência de autorização para reenvio a outra origem. Reiniciar, sair, reabrir em modo privado e cancelar o download a 50%. *(Parcial: `.part`, ETag forte 206/200/416 e política 302/303/307/308 cross-origin verdes em ASan/UBSan+LSan; teste ao vivo com 2 servidores locais, OAuth PKCE S256 e cancelamento a 50% pendente em P20.)*

**Aceite** — servidor registra sequência e métodos corretos. JS enxerga somente respostas permitidas. Sessão persistente autorizada sobrevive ao reinício, sessão privada não contamina a normal. Logout revoga acesso. Arquivo final coincide byte a byte com a fonte e nenhum parcial é apresentado como concluído. Sem uso de conta pessoal.

## Processos e mídia

### P15 — CapyJS, módulos e APIs dinâmicas

- [ ] Medir Web `src/js/capy_js2_{lexer,eval,stmt,heap,stdlib,regex,dom,webapi}.c` em conjunto com Gfx `browser_app_runtime.c`. Registrar tempo de parse, execução, GC, pausas, memória viva e erro por script. Separar fila de tarefas, microtarefas, temporizadores, rAF e checkpoints de renderização. Limitar trabalho por turno sem descartar callbacks pendentes.
- [x] Implementar módulos com resolução de URL, cache por contexto, import/export, grafo cíclico, erro de ligação, avaliação única e import dinâmico. Preservar semântica de scripts clássicos, módulos, async e defer. Nunca avaliar um módulo como script clássico só porque seu tipo foi reconhecido. *(Módulo C11 freestanding `capy_js2_modules.{h,c}` entregue com resolução relativa, dedup, ciclo seguro, erro de ligação e avaliação única; integração ao pipeline `<script type="module">` e `import()` dinâmico no runtime pendente em P15b.)*
- [ ] Priorizar semântica verificável de closures, classes, geradores, iteradores, Promise, async/await, Proxy/Reflect, typed arrays, RegExp com limites de execução e Intl com dados de locale. Registrar a edição de [ECMA-262](https://tc39.es/ecma262/) e o subconjunto de [Test262](https://github.com/tc39/test262) por recurso. TypeScript pode ser transpilado no preparo da fixture. Registrar separadamente qualquer proposta de suporte a sintaxe TS no navegador.
- [ ] Introduzir bytecode interpretado com validador, fonte e posição para erros, raízes precisas de GC e comparação com o interpretador atual. Migrar um grupo de operações por vez. Adotar orçamento por aba e fatias retomáveis para scripts grandes. Não aumentar simplesmente `max_steps`.
- [ ] Conectar Custom Elements, reações, Shadow DOM, slots, retargeting de eventos, observers e Web Workers ao DOM real. Isolar heap do worker e usar mensagens com cópia estruturada e transferência explícita. Verificar os métodos de Canvas 2D por pixels e eventos em `capy_js_canvas.c`.
- [ ] **T15** — aplicação genérica local com módulo importado duas vezes, dependência circular, elemento customizado, slot, Promise, observer, timer, worker e Canvas com teclado. Testar bundle externo de 3 MiB, erro em import, script demorado cancelado e página descartada com timers vivos. Executar o mesmo programa nos dois interpretadores.

**Aceite** — resultados, exceções e sequência observável acordada são iguais nos dois motores. Sem callbacks depois do descarte. Medir tempo até primeira interação e tarefas longas. Relatar aprovados, falhas, ignorados e timeouts com denominador fixo. Presença de objeto ou método vazio não vale como suporte. Para Custom Elements em iframe isolado, repetir após P16.

### P16 — Processos, isolamento de origem e armazenamento

- [ ] Definir processo de UI/supervisão, serviço de rede e armazenamento, renderers e workers de mídia. A UI controla navegação e ciclo de vida. O serviço aplica as políticas ao contexto emitido pelo supervisor. O renderer recebe conteúdo autorizado e publica superfícies. Usar contêineres de aplicação e workers com direitos mínimos.
- [ ] Versionar mensagem com tipo, tamanho, identificador, geração de navegação, origem atribuída pelo supervisor e possibilidade de cancelamento. Revogar canais e objetos na troca de origem e ao fechar a aba. Separar origem `(esquema, host, porta efetiva)`, site para política de cookies e contexto de navegação. Não confiar em origem declarada pelo renderer.
- [ ] Implementar iframe aninhado, sandbox, origem opaca, navegação, política de frame, `postMessage` com `targetOrigin`, foco e roteamento de entrada. Trocar processo em navegação entre origens incompatíveis. Frames de outra origem usam contexto separado. O renderer não lê diretamente arquivos, jar de cookies ou superfícies de outra aba.
- [x] Migrar Gfx `browser_app_rt_storage.c` para armazenamento por origem e partição. Separar sessão por contexto de topo, persistência normal e privada, migração versionada de registros, política de quota, falha explícita, remoção e recuperação. Nunca reutilizar o primeiro slot de outra origem ao lotar. Adicionar IndexedDB transacional após o armazenamento básico. *(Entregue em `browser_app_rt_storage.c`: 64 origens × 256 chaves lazy, `RTS_ERR_QUOTA`, partição `context_id` para `sessionStorage`, cabeçalho `CPYS1\n` e gravação atômica `.tmp`+`capy_rename` sem persistir em modo privado; IndexedDB pendente em P16b.)*
- [ ] **T16** — abrir duas abas da mesma origem, outra porta e outro esquema, iframe isolado e janela privada. Testar 33 origens e 129 chaves com quota disponível. Encerrar o renderer durante gravação, resposta tardia e transferência de quadro. Reabrir após reinício. Forçar OOM somente no processo de teste e observar os demais. *(Parcial: 33 origens, 64+1 quota, 129 chaves, `localStorage` compartilhado × `sessionStorage` isolado e separação esquema/porta verdes em ASan/UBSan+LSan; iframes/múltiplos processos renderer/OOM vivo pendentes em P16b/P20.)*

**Aceite** — dados locais compartilhados só conforme o contrato, `sessionStorage` separado por contexto, nenhum dado privado persistido. O teste de transação observa estado anterior ou novo completo. Encerrar uma aba não derruba UI, áudio ou rede de outra. O gerenciador mostra dono, tier, RAM e encerramento efetivo. Sem recursos órfãos após 100 ciclos.

### P17 — Serviços de desktop e edição real

- [ ] Fazer evolução aditiva em SO `include/kernel/syscall_gfx_abi.h`, `src/kernel/syscall_gfx.c`, `syscall_gfx_init.c`, Gfx `browser_app_input.c`, `browser_ui_forms.c`, UI `src/desktop/aguas_shell.c` e Web `src/js/capy_js2_{dom,stmt,webapi}.c`. Preservar tamanho e semântica do evento antigo. Usar canal ou estrutura negociada para texto de tamanho variável.
- [ ] Separar tecla física, modificadores, texto confirmado e composição. Cobrir teclas mortas, PT-BR/EN/ES, início/atualização/confirmação/cancelamento de IME e foco perdido. Implementar cursor por área, seleção e arraste. Integrar clipboard do sistema com gesto, foco, permissão e formatos limitados. Diálogo de arquivo concede apenas o arquivo escolhido, com cancelamento e revogação.
- [ ] Evoluir edição existente para caret por cluster, offsets DOM em unidades UTF-16, seleção entre nós, `beforeinput`, `input`, prevenção da ação padrão, desfazer/refazer, colar, preservar formatação e salvamento. Usar [Selection API](https://www.w3.org/TR/selection-api/) e [Clipboard API](https://www.w3.org/TR/clipboard-apis/) como referências.
- [ ] **T17** — clicar fisicamente no editor, digitar `capy42`, apagar o último caractere e digitar `3`. Selecionar com Shift+seta, copiar para outro controle, compor “ação”, desfazer, refazer, salvar e reabrir. Verificar texto, seleção, eventos e conteúdo recebido pelo servidor. Repetir com clipboard negado, IME cancelado e arquivo não selecionado.

**Aceite** — editor e servidor observam `capy43` na primeira verificação. Documento reaberto corresponde à versão salva com acentos e formatação. Não há caracteres duplicados, perda da seleção ou envio após cancelar o diálogo. Nenhum teste pode inserir o resultado via script para simular teclado ou usar retorno booleano de `execCommand` como única evidência.

### P18 — Superfícies de janela e áudio contínuo

- [x] **P18a** — em SO `src/kernel/syscall_gfx.c`, `syscall_gfx_init.c`, `src/drivers/gpu/virtio_gpu.c`, `vmware_svga.c`, `gpu_core.c` e Gfx `browser_render_px.c`, negociar formato, stride, tamanho, geração e ciclo livre → escrevendo → pronto → exibindo → livre. Usar buffers compartilhados e regiões danificadas, sincronização de entrega e devolução. Manter blit legado seguro quando indisponível. *(Máquina de estados e validação de dano/geração/resize entregues em `include/kernel/media_stream_abi.h` e `src/audio/audio_stream_client.c`; integração ao compositor VirtIO/SVGA pendente em P18c.)*
- [ ] **T18a** — comparar os pixels de 1.000 quadros com referência por CPU, medir bytes por frame entre processos, redimensionar durante a pintura, atrasar o compositor e matar o produtor. Testar VirtIO 2D e SVGA separadamente. Nunca anunciar aceleração 3D com base na detecção PCI. *(Parcial: 1.000 ciclos da máquina de estados `FREE→WRITING→READY→DISPLAYING→FREE`, recusa durante `DISPLAYING`, geração stale e resize verdes em ASan/UBSan+LSan; comparação de pixels em VirtIO 2D e SVGA vivos pendente em P18c/P20.)*
- [x] **P18b** — em SO `src/kernel/syscall_native.c`, `src/audio/audio_service.c`, `audio_mixer.c` e Gfx `browser_media_stream.c`, introduzir stream por cliente com formato negociado, cursores por frame, relógio de amostras, timestamps, capacidade, espera por espaço e contadores de underrun/overrun. Definir pausa, mute, seek, flush, drain, mixagem e encerramento. Manter PCM/WAV curto compatível. *(Ring por cliente `capy_astream_*` entregue sem teto monolítico de 2 MiB/11 s; ligação ao `audio_service.c` / syscall de stream e captura no guest pendentes em P18c.)*
- [ ] **T18b** — dois tons conhecidos em streams separados por 120 s, alternar mute e pausa, provocar subalimentação, recuperar e fechar uma das fontes. Capturar a saída efetiva do dispositivo virtual. Medir frequência, duração, energia, lacunas e posição do áudio. *(Parcial: 120 s / `5.760.384` frames / `23.041.536` B estéreo em 2 streams independentes, silêncio exato no mute, underrun+recuperação e fechamento isolado verdes em ASan/UBSan+LSan; captura de waveform na saída virtual do guest pendente em P18c/P20.)*

**Aceite** — memória de superfície não é reciclada durante exibição. Caminho compartilhado evita a cópia integral da fronteira medida. Nenhum frame residual após resize. Áudio ultrapassa 2 MiB e 11 s sem carregar todo o arquivo, sem lacunas não induzidas no cenário nominal. Mute resulta em silêncio medido para a fonte isolada. Encerramento de uma fonte não interrompe a outra.

### P19 — Player, MSE e cobertura de formatos

- [ ] Em Codec `src/video/mp4_{demux,audio_demux,stream}.c`, `webm_demux.c`, `src/audio/`, `src/image/` e Gfx `browser_media.c`, `browser_media_stream.c`, `browser_media_internal.h`, distinguir dados insuficientes, fim de stream, formato inválido e quota. Conectar o consumidor real à API incremental. Não considerar o teste isolado do demux suficiente.
- [ ] Integrar Range validado, MP4 com metadados no começo e no fim, fMP4 com múltiplos `moof/trun`, WebM, buffers por intervalo, DTS/PTS, escalas de tempo, atraso de codec, seek por quadro-chave e descarte de dados antigos. Usar áudio como relógio de apresentação, controlar drift e descartar quadros atrasados com métrica.
- [ ] Para [Media Source Extensions](https://www.w3.org/TR/media-source-2/), testar sourceopen, appendBuffer, updating, updateend, remove, abort, endOfStream e revokeObjectURL. Cobrir append posterior à criação do blob, troca de qualidade, reconexão e janela retroativa. Usar manifesto adaptativo controlado com duas qualidades e segmentos separados de áudio e vídeo.
- [ ] Validar H.264/AAC e Vorbis existentes. Implementar em fatias independentes VP8, VP9 e Opus. Ampliar cache conforme visibilidade e orçamento. Tratar imagens animadas e transparência. Habilitar `canPlayType` e `isTypeSupported` somente quando o caminho integral funcionar para o perfil anunciado.
- [ ] **T19** — fixtures com relógio e pulsos conhecidos de 120 s e 10 min, progressivo e MSE com áudio, conteúdo maior que 16 MiB, mais de 256 amostras por fragmento, corte entre caixas, seek, pausa e retomada. Comparar quantidade, posição, tamanho, PTS e DTS com referência independente. Exercitar 97 imagens e três vídeos sob pressão. Testar falha de uma faixa sem travar as outras.

**Aceite** — apresentação e captura de som verificadas no guest. Para o cenário nominal proposto, deriva absoluta p95 até 80 ms, nenhuma lacuna inesperada e memória estabilizada com janela limitada por tempo. Comparar instantes após seek, quadros por segundo, descartes e underruns. Igualdade de offsets sozinha não comprova sincronia. Registrar por formato, perfil e resolução o que reproduz em cada VM.

## Extensões de escopo

A lista abaixo preserva o objetivo ampliado do pedido. A seção 19B continua definindo o fechamento oficial. Planejar, medir e reportar estas entregas separadamente dos requisitos já explícitos. Se um contrato ativo exigir uma extensão, ela passa a bloquear o respectivo consumidor. Uma limitação pendente continua visível mesmo depois de P20.

| ID e pré-requisitos | Checklist de execução | Caso de teste e condição de aceite |
|---|---|---|
| X01 · P02, P03, P05, P10 | [ ] Comparar ELF estático, PIE e linker nativo. Se necessário, especificar relocations aceitas, TLS por thread, resolução local de bibliotecas verificadas, símbolos, RELRO, inicialização e versionamento. Inventariar libc/libm, sincronização, suporte de compilador e necessidade de C++. | **TX01** — migrar um utilitário de prova, comparar tamanho, RSS e tempo de início. Dependência ausente, versão errada ou relocação desconhecida abortam antes da entrada. Manter caminho C11 estático. C++ no alvo exigiria decisão explícita de mudança do contrato C11. |
| X02 · P02, P10, P15, P16 | [ ] Entregar WebAssembly interpretado com validação, limites, imports explícitos, traps e orçamento. Medir bytecode antes de avaliar JIT opcional para JS/Wasm. Exigir W^X comprovado, permissões específicas e fallback. | **TX02** — comparar resultado e exceções de corpus idêntico, memória crescente limitada, cancelamento e processo sem direito de execução dinâmica. JIT permanece indisponível até benefício mensurado e revisão da política. |
| X03 · P12–P16 | [ ] Entregar WebSocket com cancelamento, frames, ping/pong e fechamento. Integrar Service Workers com origem elegível, escopo, instalação, atualização, cache, expiração e recuperação offline. Avaliar QUIC e [HTTP/3](https://www.rfc-editor.org/rfc/rfc9114.html) sobre UDP em etapa própria. | **TX03** — servidor de eco local, conexão encerrada no meio, aplicação offline após reinício, worker atualizado sem misturar caches. Com UDP indisponível, fallback h2/h1 sem duplicar POST nem enfraquecer validação TLS. |
| X04 · P15–P16, P18 | [ ] Implementar WebCrypto via biblioteca mantida, chaves não exportáveis, contexto seguro e permissões. Para WebAudio, conectar grafo, agendamento e resampling à saída PCM. | **TX04** — vetores públicos de interoperabilidade, parâmetros inválidos recusados e exportação indevida negada. Comparar tom programado e silêncio offline e na saída do guest. Nenhuma primitiva criptográfica improvisada. |
| X05 · P11, P16, P18 | [ ] Avaliar backend 3D nativo, VirGL quando disponível, validação de comandos, shaders e perda de contexto. Tratar WebGL, WebGPU e decode por hardware como capacidades distintas. Manter caminho software. | **TX05** — cena determinística com textura e shader, resize, reset de dispositivo e falta de VRAM. Comparar imagem, tempo, cópias e recuperação. Testar exposição de API e fallback por dispositivo separadamente. |
| X06 · P18–P19 | [ ] Adicionar AV1, AVIF, MP3 e FLAC individualmente. Cobrir GIF, WebP, APNG, SVG e AVIF animados. Registrar proveniência, licença, custo de CPU, perfis, limites de dimensão e descarte. | **TX06** — por formato, validar corpus licenciado normal, truncado e acima da quota. Comparar quadros, cor, transparência, duração e PCM com oráculo. Não anunciar decoder por existir apenas um demuxer. |

## Aceite integrado

### P20 — Roteiro de demonstração e decisão

- [ ] Fixar o mesmo conjunto de binários, fontes, conteúdo e versão de servidor para QEMU e VMware. Usar perfis mantidos de 4 vCPUs, **pelo menos 2 GiB**, UEFI e E1000. Registrar controlador gráfico, áudio, aceleração, DPI, resolução, tempo e estado da rede. Adicionar 1 GiB apenas para estresse e 4 GiB para escala.
- [ ] Rodar cada cenário controlado nos dois hipervisores, no Firefox e, quando disponível, Chromium com versão fixada. Obter pelo menos três execuções independentes, uma delas com cache frio. Guardar resultados brutos, zeros, erros e outliers. Não misturar percentis de plataformas distintas.
- [ ] Manter comparações públicas em diretório externo aos motores. Sem automação de contas reais. Se aparecer consentimento, CAPTCHA, login ou bloqueio, registrar ponto de parada e resultado não observado. Não substituir o site por HTML próprio, trocar UA ou simular êxito por HTTP 200.
- [ ] Reabrir desktop, browser e documento após reinício. Encerrar a aba mais pesada. Verificar estabilidade das demais, reservas, ausência de corrupção de heap, panic, congelamentos e VMs da execução em aberto.
- [ ] Consolidar critérios do mestre versus extensões. Registrar falhas, bloqueios, deriva documental e regressões. Só propor encerramento oficial com as evidências exigidas e sem pendências obrigatórias.

| Cenário | Estímulo verificável | Resultado que permite aceitar |
|---|---|---|
| E01 · instalação | Instalar, abrir pelo disco, atualizar e interromper no meio | Binário e fonte correspondem ao mesmo manifesto. Slot íntegro recuperável e boot em ambos os hipervisores. |
| E02 · `/` e `/parity` | Árvore HTML malformada, script válido grande, noscript, tabela, temas, fontes, imagem, SVG, Canvas, fetch e storage | Marcadores observados no DOM e no quadro final. Scripts completos, foco e geometria corretos. Sem redirecionamento inerte. |
| E03 · `/login` | Formulário e Fetch independentes com `POST → 302 → GET /dashboard`, depois `/api/me`, logout e nova sessão | Rastro sanitizado no servidor e UI de usuário de teste. Cookie protegido invisível ao JS. Renovação e recusa após logout. |
| E04 · `/office` | Digitar, selecionar, copiar, editar, salvar, recarregar e reabrir | Texto e seleção reais, POST do conteúdo esperado e leitura posterior. Gráfico Canvas e SVG preservados. |
| E05 · `/video` | Progressivo 206 e MSE, primeiro mudos, depois áudio isolado por fonte. Pausa, retomada e seek | Capturas em instantes distintos, relógio avançando, waveform da saída, A/V dentro da meta e reprodução maior que 11 s. |
| E06 · download | Interromper, retomar, trocar validador, esgotar espaço e cancelar | Hash final e tamanho iguais, sem arquivo corrompido visível nem reenvio inesperado. |
| E07 · aplicação e jogo | Módulos, componente customizado, iframe, worker, teclado, mouse, Canvas 2D e rAF | Estado muda com entrada real. Foco e timer continuam corretos após saída e retorno à aba. |
| E08 · carga | Abrir dez aplicações, documento grande, música e navegação lenta. Pressionar memória de uma aba | Mouse e desktop atendem à meta. Serviço de áudio continua. Apenas o processo alvo é encerrado e sua memória é devolvida. |
| E09 · termômetros externos | example.com, google.com com imagens, bing.com, facebook.com e youtube.com com player | Para cada par, comparar elementos visíveis, interação, recursos e reprodução onde aplicável. Registrar variação de conteúdo, login exigido, falha ou equivalência. Uma página local aprovada não aprova a pública. |

### Medição sem falsos positivos

A seção 19B define os requisitos oficiais. Os números abaixo são **metas iniciais propostas** para tornar a avaliação objetiva. P00 deve registrar o equipamento, o método e o orçamento antes da primeira mudança. Se uma meta precisar ser revista, preservar os resultados anteriores e justificar a decisão. Não mover o limite depois de ver a falha.

| Métrica | Procedimento | Meta proposta |
|---|---|---|
| Área de conteúdo | Medir viewport CSS real excluindo chrome do navegador, escala e barras. Fixar fontes, idioma, tema, scroll e zoom. | Mesmas dimensões nas fixtures. Comparação nominal sugerida de 1.280 × 720 CSS px e uma largura estreita. |
| Geometria | Exportar caixas de texto, formulário, ícones, cabeçalho, rodapé e vídeo. Comparar x/y/largura/altura, baseline e alvo clicado. | Desvio por borda até 2 px CSS, texto de referência até 1 px na linha selecionada, nenhum alvo crítico inacessível. |
| Imagem | Capturar quadro após marcador do documento correto, fontes prontas e duas pinturas estáveis. Fixar relógio em animações e instante no vídeo. Calcular diferenças RGB e inspecionar pares lado a lado. | Nas fixtures estáticas com os mesmos ativos, até 1% dos pixels com diferença máxima por canal acima de 16/255. Publicar máscara, diff bruto e causa. Não mascarar conteúdo faltante. |
| Resposta | Relógio monotônico do mesmo domínio entre evento de entrada e apresentação. Pelo menos 200 eventos por execução sob E08. Medir rede separadamente. | p95 até 50 ms e p99 até 100 ms. Nenhuma pausa de interface de 500 ms ou mais provocada por JS, I/O ou mídia. |
| Desempenho | Comparar mediana de cinco execuções frias e cinco quentes por perfil, mesma fixture e condições. Medir boot, abertura, primeiro conteúdo e primeira interação. | Investigar regressão acima de 10% frente a P00. Aceitar exceção somente documentada e compatível com o critério superior. |
| Memória e estabilidade | 100 ciclos de abrir, navegar, cancelar e fechar, mais 30 min de carga mista. Coletar RSS, pico, páginas, filas, FDs, threads, sockets e cache antes/depois de esvaziar. | Zero vazamentos detectados, zero recursos órfãos e nenhuma tendência de alta sem explicação. Cache contabilizado à parte com descarte comprovado. |
| Conformidade | Fixar revisões e seleção de [Web Platform Tests](https://web-platform-tests.org/running-tests/) e Test262. Registrar `pass/fail/skip/timeout/crash` e motivo de cada exclusão. | 100% dos casos obrigatórios definidos antes da fase, zero regressões não justificadas no corpus anterior e nenhuma alegação de cobertura integral por amostragem. |

**Como decidir a comparação visual.** Uma captura do quadro anterior, uma página de desafio ou conteúdo diferente por região não entram no cálculo de paridade. Conservar essas imagens como diagnóstico. Para E09 anotar separadamente a caixa de busca e o botão de login, os ícones e a imagem de fundo, os glifos e o tema, a cadeia de navegação, a hidratação da aplicação e o início do player. Reproduzir cada divergência numa página local mínima antes de alterar o motor.

**Organização da evidência.** Criar fora dos fontes uma pasta por execução, revisão e hipervisor. Usar nomes `ff_<caso>.png`, `chromium_<caso>.png`, `capy_<caso>.png`, `diff_<caso>.png`, `metrics.json`, `requests-redacted.log` e `audio.wav` quando aplicável. Preservar o bruto e o recorte de conteúdo. Guardar navegação, hash da fixture e tempo de captura. Um timeout gera evidência de falha, nunca um screenshot aprovado.

O harness de comparação (`compare_firefox_capy.py`) deve ser executado a partir do ambiente local de testes. A cópia consultada passa 1.024 MiB ao QEMU, usa espera fixa e inclui exemplos sintéticos de login. O POST automático original usa `/api/login`. E03 exige também `/login` com 302 observado no servidor. Preparar perfil descartável de pelo menos 2.048 MiB, remover dados sensíveis dos logs, validar o viewport real, aguardar marcadores e usar um adaptador VMware independente. O harness antigo sozinho não certifica P20. Usar diretório temporário acessível ao Firefox Snap sob `~/ff_tmp/` quando aplicável.

## Validação reproduzível

Os comandos são instruções para uma execução futura, a partir da raiz do ecossistema. Conferir os alvos nos Makefiles da revisão ativa. Selecionar os testes pelo impacto da fatia e executar a bateria completa no marco integrado. Nenhum comando desta seção indica uma execução concluída. Não disparar invocações simultâneas de `make` em CapyOS. `-j8` aplica-se a uma única invocação.

### Qual teste ampliar primeiro

| Fases | Arquivos de teste existentes | O que acrescentar |
|---|---|---|
| P01–P03 | SO `tests/kernel/test_syscall_native.c`, `test_elf_bounds.c`, `test_vmm_anon_regions.c`, `test_vmm_cow.c`, `test_pmm_refcount.c`, `test_process_destroy.c` | Matriz de ABI, leitura curta, falha no N-ésimo mapeamento, permissões, shootdown e rollback. |
| P04–P05 | SO `tests/kernel/test_container_quotas.c`, `test_pmm.c`, testes de cache de payload e do agente de atualização | Falha antes da publicação, exaustão por família, reserva preservada, contabilidade após kill. |
| P06–P09 | Web `tests/test_html.c`, `test_style.c`, `test_page.c`, `test_forms.c`. SO `tests/userland/test_browser_pipeline.c`, `test_browser_render_pixel.c` | Árvores esperadas, medidas de glifos, estilo após mutação, geometria, clip e hit-test. |
| P10–P12 | SO `tests/kernel/test_task.c`, `test_smp_scheduler.c`, `test_syscall_pipe_priority.c`, `tests/net/test_syscall_net.c`, `test_tcp_throughput.c` | Concorrência determinística, gerações, fechamento durante espera, transferência e perda de consumidor. |
| P13–P14 | SO `tests/userland/test_capylibc_net_http_client.c`, `test_browser_interactive_e2e.c`, `tests/net/test_browser_fetch.c`, `test_browser_navigation.c`, `test_http_cookies.c`, `test_browser_security_features.c`. Web `tests/test_download.c`, `test_session.c` | Servidor local multiorigem, redirecionamentos, ordem, status, headers, cache, corpos e cancelamento. |
| P15–P17 | Web `tests/test_js_v2.c`, `test_interactive.c`. SO `tests/net/test_browser_js_dom.c`, `tests/userland/test_browser_interactive_e2e.c`, `tests/kernel/test_syscall_gfx.c` | Comportamento de APIs, descarte de VM JS, isolamento, sequência de eventos e bytes salvos. |
| P18–P19 | SO `tests/kernel/test_syscall_native.c`, `test_syscall_gfx.c`, `tests/net/test_browser_media.c`. Codec `tests/video/test_mp4_fragments.c`, `test_video_h264_containers.c` | Estado de buffer, sincronização, fragmentos, vídeo e áudio capturados. Verificar se o binário de teste liga o código real ou só um adaptador. |
| [P20](#p20--roteiro-de-demonstração-e-decisão) | Comparador externo e testes de VM mantidos em SO `tools/scripts/` | Manifesto comum, viewport, marcador de estado, rede, áudio, assinatura dos artefatos e relatório por hipervisor. |

### 1. Inventário e testes rápidos

```bash
git -C CapyOS status -sb
git -C CapyBrowser status -sb
git -C CapyCodecs status -sb
git -C CapyUI status -sb
git -C CapyOS log -1 --oneline
git -C CapyBrowser log -1 --oneline
git -C CapyCodecs log -1 --oneline
git -C CapyUI log -1 --oneline
vmrun -T ws list
```

Escolher as linhas relevantes. Encerrar a sequência dependente ao primeiro erro. Antes de executar um alvo que limpa artefatos, preservar evidência válida e confirmar a área de build utilizada.

```bash
make -C CapyOS sdk-check test-sdk-native-v1
make -C CapyOS test-container-quotas test-smp-scheduler
make -C CapyOS test-update-payload-cache test-update-agent test-update-payload-budget
make -C CapyOS test-capypkg-parallel update-ab-selftest
make -C CapyBrowser test-html test-style test-page test-forms
make -C CapyBrowser test-js-v2 test-interactive test-session test-download
make -C CapyOS test-tcp-throughput test-capylibc-net test-capylibc-net-http-client
make -C CapyOS test-browser-fetch test-browser-navigation test-browser-security
make -C CapyOS test-browser-interactive-e2e test-browser-pipeline test-browser-media
```

**Sanitizadores de host.** Confirmar compilação **e** link com ASan/UBSan nos binários exercitados. Incluir detecção de vazamento e parada em erro. Usar saída separada e recompilar após mudança de flags. Não presumir que todos os alvos herdaram as flags de `make test`. Exemplo para os testes portáteis do motor, com diretório novo em cada revisão.

```bash
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
make -C CapyBrowser BUILD_DIR=build/asan-16b \
  CFLAGS='-std=c11 -Wall -Wextra -Werror -pedantic -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer' \
  LDFLAGS='-fsanitize=address,undefined' \
  test-html test-js-v2 test-style test-interactive
```

Para Codec e SO, inspecionar cada receita e aplicar o mesmo requisito aos testes afetados. Em concorrência, alternar a ordem de execução das threads de forma determinística e repetir com várias vCPUs na VM. Usar `-fstack-usage` no build de diagnóstico para estimar a maior cadeia, incluindo chamadas aninhadas e recursão. O tamanho de uma função individual não prova o de toda a cadeia.

### 2. Integração de produtores e consumidores

```bash
make -C CapyCodecs validate &&
make -C CapyBrowser validate &&
make -C CapyUI validate &&
make -C CapyUI lint-desktop-session CAPYOS_INCLUDE=../CapyOS/include &&
make -C CapyOS -j8 test audio-selftest test-compositor-v2-effects \
  test-capylibc-net test-capylibc-net-http-client test-browser-fetch \
  test-browser-shell test-browser-pipeline test-browser-js-dom \
  test-browser-media layout-audit version-audit
```

Exigir código de saída zero e `Warnings: none` com arquivos realmente examinados no layout do SO. Auditar separadamente os arquivos C de Web e Codec. Se mudar pacote, ABI ou dependência, repetir empacotamento, checagem de compatibilidade e validação de pins conforme [matriz de integração](../reference/integration/compatibility-matrix.md) e `governance/QUALITY_GATES.md`. Não elevar versão nem publicar release automaticamente.

### 3. Provas em VMs

Usar somente os alvos aplicáveis. Os testes JS/DOM e multifetch podem executar `clean` e gerar imagens instrumentadas. Não reaproveitar sua ISO como release. Conferir antes os parâmetros do provedor, RAM, ISO, diretório descartável, servidor de teste e limites de espera. O multifetch VMware requer servidor controlado acessível e cacheável. Não alterar `~/vmware/CapyOS/CapyOS.vmx` nem desligar VMs alheias.

```bash
make -C CapyOS smoke-x64-qemu-smp
make -C CapyOS smoke-x64-vmware-smp
make -C CapyOS smoke-x64-qemu-antifreeze-container
make -C CapyOS smoke-x64-vmware-antifreeze-container
make -C CapyOS smoke-x64-qemu-browser-multifetch
make -C CapyOS smoke-x64-vmware-browser-multifetch
make -C CapyOS smoke-x64-qemu-browser-js-dom
make -C CapyOS smoke-x64-vmware-browser-js-dom
make -C CapyOS smoke-x64-qemu-virtio-gpu-effects
make -C CapyOS smoke-x64-vmware-compositor-60fps
vmrun -T ws list
```

Cada linha é um teste independente. A prova integrada E01–E09 requer execução adicional sobre o artefato final. Se o ambiente não permite iniciar um hipervisor, classificar **bloqueado**, com mensagem de erro sanitizada. Registrar a finalização de cada processo QEMU criado e conferir `Total running VMs: 0` ao encerrar uma sessão iniciada sem outras VMs.

### 4. Build limpo e medição final

Confirmar o toolchain ELF e o espaço livre. Executar por último, depois de preservar o que for necessário. Se o layout de instalação mudar em P03–P04, adaptar os caminhos do ELF e do manifesto de modo explícito e conferir também os binários instalados.

```bash
make -C CapyOS clean &&
make -C CapyOS -j8 all64 &&
make -C CapyOS iso-uefi manifest64 release-checksums verify-release-checksums &&
readelf -lW CapyOS/build/userland/bin/capygfx/capygfx.elf &&
sha256sum CapyOS/build/CapyOS-Installer-UEFI.iso
```

Para cada `PT_LOAD`, calcular fim exclusivo como **VirtAddr + MemSiz**, verificando overflow. Comparar o máximo gravável com a fronteira autorizada da revisão. Conferir flags de execução, BSS, entrada, ausência de importações do host, mapa do link do kernel e ausência de objetos AAC de userland. Conferir qual ISO foi realmente gerada e inicializada, inclusive variantes. Para preparação de release, seguir também o gate `make -C CapyOS release-check` e as fronteiras de autorização de assinatura e publicação. Depois das provas finais, repetir a verificação das VMs.

## Controle de entrega e passagem de bastão

**Estados por caixa** — pendente, em execução, bloqueada, reprovada ou aceita. Uma caixa marcada exige evidência identificada. Cada referência a uma fase posterior indica uma repetição de integração, sem bloquear o teste isolado anterior. Por exemplo, P06 valida uma fonte local com adaptador determinístico. P08 repete a seleção pela cascata e P14 repete o carregamento remoto com CORS.

| Sinal de parada | Ação imediata | Condição para retomar |
|---|---|---|
| ABI incompatível ou consumidor antigo quebrado | Suspender a ativação, guardar o caso e restaurar o caminho compatível | Combinações suportadas passam na matriz. |
| Falha de boot, dados incompletos ou confiança inválida | Manter o slot verificado, interromper a promoção e coletar o primeiro erro | Boot independente e recuperação comprovada após a correção. |
| Heap corrompido, W^X violado, credencial exposta ou isolamento rompido | Desativar a nova rota no laboratório, proteger evidência sensível e interromper o aceite | Correção, teste de regressão e nova validação do consumidor. |
| Travamento, uso crescente de memória ou áudio interrompido | Voltar ao caminho estável, identificar a primeira revisão que diverge e comparar contadores | Mesma carga, sem falha e dentro do orçamento acordado. |
| Hipervisor, conta ou desafio humano indisponível | Registrar bloqueio, sem simular sucesso ou contornar proteção | Evidência independente do cenário faltante. |
| Contexto ou cota perto do limite | Evitar nova refatoração ou build longo. Estabilizar a fatia e produzir a ficha abaixo | Próxima sessão conhece o último teste válido, o estado local e o próximo comando. |

### Ficha para copiar a cada entrega

- [ ] **Identificação** — ID da fase e da caixa, hipótese, proprietário, consumidor, hashes iniciais e finais, branch e `git status` por repositório.
- [ ] **Escopo** — contrato anterior e novo, arquivos e linhas, efeito observável, migração, fallback, limites ainda ativos e como reverter a ativação.
- [ ] **Prova antes e depois** — teste que falhava, entrada, resultado esperado, resultado observado, comando, código de saída e caminho do log sanitizado.
- [ ] **Medições** — configuração, tamanho da amostra, p50/p95/p99, memória, pilha, recursos vivos, ELF, SHA-256 e gravação de áudio quando aplicáveis.
- [ ] **Comparação** — pares Firefox/Capy, diff, Chromium quando disponível, inspeção visual, servidor e capturas QEMU e VMware identificadas separadamente.
- [ ] **Decisão** — aceitar, reprovar ou bloquear. Enumerar itens não testados e motivo. Confirmar VMs encerradas, commits locais autorizados ou alterações preservadas.
- [ ] **Continuidade** — motivo da pausa, limite observado de contexto ou cota quando disponível, primeiro ID pendente, caminho e função, próximo comando e condição exata de sucesso.

O relatório final deve separar **aceite da Etapa 16B**, **extensões entregues**, **lacunas restantes** e **comparações efetivamente observadas**. Paridade com um navegador de produção só pode ser relatada para o escopo, a versão e o corpus medidos.

## Registro de Execução (Fichas)

### Ficha P00 / T00 — Base reproduzível e riscos de integração (ACEITA com observações)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P00` / `T00` | Dono: Integração (sem alteração funcional em código).
  - Branches e hashes iniciais (= finais): `CapyOS` `feat/etapa16-native-ecosystem-sdk-perf` @ `377801c`; `CapyBrowser` `main` @ `3aae6cf` (ahead 4); `CapyCodecs` `main` @ `657da55` (ahead 4); `CapyUI` `feat/etapa15-aguas-do-brasil-shell` @ `03cbf78`.
  - Versões/pins: `CapyOS` `0.16.0+20261213` (`VERSION.yaml`), `CapyBrowser` `0.8.0` (`release_gate.py metadata` OK), `CapyCodecs` `0.2.0`, `CapyUI` `2.29.0`, `CapyAI` `0.3.1`, `CapyAgent` `0.1.0`, `CapyLang` `0.2.0`, `CapyBenchmark` `0.0.13`.
  - Ferramentas/oráculos: `x86_64-elf-gcc 13.2.0`, `gcc 15.2.0`, `QEMU 10.2.1`, `Mozilla Firefox 162.0.1`, `Google Chrome 159.0.8154.112`, `/home/henrique/src/firefox-ref` presente (somente leitura), `vmrun` disponível, `Total running VMs: 0`. Espaço em disco `/`: `5,8 GiB` livres (94% uso).
- **Inventário de limites e divergências confirmados:**
  - **Syscalls:** `include/kernel/syscall_numbers.h:121` define `SYSCALL_COUNT = 56` (`SYS_EXIT=0 .. SYS_AUDIO_PCM_PLAY=55`), divergindo da doc histórica Etapa 16 (`55`). Handlers registrados em `syscall.c`/`syscall_net.c`/`syscall_gfx.c`/`syscall_native.c`: `SYS_DUP(19)`, `SYS_DUP2(20)`, `SYS_RENAME(25)`, `SYS_SETUID(37)`, `SYS_SETGID(38)`, `SYS_IOCTL(40)` são `NULL`; `SYS_GETCWD(26)`/`SYS_CHDIR(27)` retornam `-1`; não há `SYS_MPROTECT`, threads/futex ou `poll`/`epoll`.
  - **Memória/ELF/argv:** `VMM_LOW_KERNEL_CLONE_BASE = 0x04000000` (`vmm.c:59`); `VMM_USER_MMAP_BASE = 0x0000200000000000`, `sys_mmap` máx `512 MiB`/chamada; `KHEAP_DEFAULT_SIZE = 96 MiB` (`kmem64.c:12`); `elf_load_from_file` lê arquivo inteiro com `kmalloc(fsize)` até `128 MiB` (`elf_loader.c:278-301`); `elf_load_segments` ignora `PT_DYNAMIC`/`PT_INTERP`; `sys_exec_fp` (`syscall.c:757`) resolve apenas `embedded_progs_lookup` e ignora `argv`; `user_init.c:468` usa `/bin/capygfx` embutido; `crt0.S` passa `RAX -> RDI` (`rank`), sem `argc/argv/envp`.
  - **Processos/cotas/rede/mídia:** `PROCESS_MAX=128`, `PROCESS_FD_MAX=32`, `TASK_MAX_COUNT=64`, 1 `main_thread`/processo, `process_wait` com `task_yield()`. `CAPY_TIER_APP_CONTAINER`: até 1/4 RAM user (teto `49152` págs = `192 MiB`), `max_fds=32`; `BACKGROUND_WORKER`: `32768` págs (`128 MiB`). `TCP_MAX_CONNECTIONS=8`, `TCP_SEND_BUF_SIZE=16 KiB`, `SOCKET_MAX=16`, apenas `AF_INET`. `HTTP_MAX_HEADER_VALUE=512` (`include/net/http.h:25`) e `CAPY_HTTP_MAX_HEADER_VALUE=512` (`capy_net.h:176`). `HTTP_MAX_RESPONSE_SIZE=8 MiB`, `UPDATE_AGENT_PAYLOAD_MAX_BYTES=64 MiB`, `CAPYPKG_PAYLOAD_MAX=64 MiB`, `CapyBrowser/tools/release_gate.py MAX_PACKAGE_BYTES=256 MiB`. `capy_tls_backend.c:293` fixa `BR_TLS12`; `Makefile:1075` usa `-DBR_AES_X86NI=0 -DBR_SSE2=0`. `syscall_native.c:16` limita WAV em `2 MiB` global. `browser_font.c:10` usa `207` glifos bitmap (`font_noto_pack.bin`).
  - **Separação AAC:** `aac_decode.c`/`aac_syntax.c` ligam exclusivamente em `capybrowser-gfx` (userland), ausentes de `CAPYOS64_OBJS`.
  - **Dívida `<= 900` LOC:** `CapyOS` `audit_source_layout.py --strict` **PASS** (`Warnings: none`, `tls_trust_anchors.c` 8196 linhas isento pelo auditor; próximos do teto: `ahci.c` 891, `audio_service.c` 888, `tls.c` 883, `nvme.c` 883). `CapyCodecs`: 0 arquivos `> 900`. `CapyBrowser`: **5 arquivos `> 900`** (`capy_js2_dom.c` 1379, `css_style.c` 1352, `capy_js2_eval.c` 997, `capy_js_canvas.c` 910, `capy_js2_heap.c` 901).
  - **Correções prévias preservadas (não reimplementar):** scripts grandes (600 kB JS OK em `capy_run1.png`/`capy_parity.png`), `<noscript>`/`<template>` sem redirect, edição real (`capy42`+BS+`3` → `[Editado]capy43`, `POST /edited 200` em `audit16B-20261221`), cookies `POST /login 302` (`httpOnlyHidden=true`) e fMP4/MSE (`test_mp4_fragments` e `capy_video.png` frame 27/29).
- **Artefatos e ELF (antes de P01):**
  - `CapyOS/build/capyos64.bin`: `8,418,400` bytes (`sha256: af06f016...367e`, `> 8 MiB`).
  - `CapyOS/build/boot/uefi_loader.efi`: `212,750` bytes (`sha256: 41ad54e7...1588`).
  - `CapyOS/build/CapyOS-Installer-UEFI.iso`: `76,124,160` bytes (`sha256: 8cbb4dab...5433`).
  - `CapyOS/build/userland/bin/capygfx/capygfx.elf`: `1,119,832` bytes (`sha256: efd358e3...3cca`). `PT_LOAD` gravável: `VirtAddr=0x004fbfd8`, `MemSiz=0xf21ad8`, fim exclusivo `0x0141dab0` (`< 0x04000000`, folga `~43,9 MiB`).
  - `CapyOS/assets/display/font_noto_pack.bin`: `116,640` bytes (`sha256: 13490fa3...23cf`).
- **Gates baseline executados (evidência em `scratch/p00-baseline-20261221/`):**
  - `CapyBrowser` ASan/UBSan + `detect_leaks=1` (`build/asan-p00`): **PASS** (`rc=0`, `test-html` 35/0, `test-js-v2` 38/0, `test-style` 60/0, `test-interactive` 57/0, `test-page` 18/0, `test-forms` 33/0, `test-session` 25/0, `test-download` 38/0). `version-check`: **PASS** (`0.8.0` vs `0.16.0+20261213`).
  - `CapyCodecs validate`: **PASS** (`rc=0`, inclui `test_aac_decode` e `test_mp4_fragments` no `Makefile`).
  - `CapyUI validate` + `lint-desktop-session`: **PASS** (`rc=0`, 348 contratos `capy-ui-widget v2.22`).
  - `CapyOS` baseline (`sdk-check`, `test-sdk-native-v1`, `test-container-quotas` [ASan/UBSan], `test-smp-scheduler` [ASan/UBSan], `test-update-payload-cache`, `test-update-agent`, `test-update-payload-budget`, `test-capypkg-parallel` [ASan/UBSan], `update-ab-selftest`, `test-tcp-throughput`, `test-capylibc-net`, `test-capylibc-net-http-client`, `test-browser-fetch`, `test-browser-navigation`, `test-browser-security`, `test-browser-interactive-e2e`, `test-browser-pipeline`, `test-browser-media`, `test-browser-js-dom`, `test-browser-shell`, `test-compositor-v2-effects`, `audio-selftest`, `layout-audit`, `version-audit`): **PASS** (`rc=0`, `versao stable alinhada`, `Warnings: none`). Nota: quando `$HOME/cross/bin` não está no `PATH` e sem `TOOLCHAIN64=elf`, `Makefile` faz fallback para `x86_64-linux-gnu`.
- **Prova T00 (`scratch/p00-baseline-20261221/run_t00.py`, `manifest.json`, `metrics.json`, `requests-redacted.log`):** **PASS** (`rc=0`).
  - **Perfil CapyOS:** QEMU UEFI, 4 vCPUs, **2048 MiB RAM**, E1000, `virtio-vga` (`fb=1280×800`), janela browser `860×580` (`[210,110,1070,690]`), toolbar `72 px`, **viewport útil `860×508`** (`[210,182,1070,690]`).
  - **Perfil Firefox 162.0.1:** headless, solicitado `860×508`, efetivo **`860×520`** (`outer=860×594`, `dpr=1`, diferença `-12 px` na altura).
  - **Reprodutibilidade:** `ff_run1` vs `ff_run2`: DOM idêntico (`nodeCount=21`, `h1/btn/inputRect` exatos), `diff_gt16_pct=0.0%`. `capy_run1` vs `capy_run2`: `GET /parity 200` (`601008` B, `nodes=30` no debugcon), banner `green_ok`, `diff_gt16_pct=0.0%`. Tempos CapyOS: boot→desktop `50.76s` / `49.61s`, launch wait `7.28s` / `7.26s`, nav wait `9.06s` / `9.04s`.
  - **Navegação lenta:** `/parity` → `/slow` (delay `6 s`, captura aos `1.5 s`): CapyOS exibiu banner `amber_loading` com `0.0%` diff frente à página A; harness **rejeitou o frame antigo** (`stale_frame_rejected=true`). Firefox manteve `/parity` (`accepted_as_b=false`). Mesmo defeito observado no histórico `audit16B-20261221/capy_youtube.png` (banner âmbar `Carregando pagina...` sobre tela do Facebook).
  - **Achados visuais da referência (`audit16B-20261221` + `T00`):** glifo `→` (`&rarr;`) renderiza como tofu `□` (P06); ícone de cadeado exibido mesmo em HTTP (revisar na toolbar); `capy_google.png` recebe HTML degradado sem JS moderno (`Fazer login` sobreposto a `Imagens`); `capy_edited.png` insere `[Editado]capy43` em linha separada vs prefixo inline no Firefox (P17).
- **Não testado / bloqueado nesta fase:** baseline VMware (reservado a P04/P20), telemetria automática interna de RSS/FDs/CPU/DOM no guest (P01/P05/P15) e comparação RGB pixel-a-pixel FF×Capy no T00 (bloqueada por viewport `860×520` vs `860×508` e glifo `→` ausente; fica reaberta em P06–P09).
- **Decisão:** **P00/T00 ACEITA.** Avançar para **P01**.

### Ficha P01 / T01 — Contratos nativos e compatibilidade (ACEITA)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P01` / `T01` | Produtor: `CapyOS` (`syscall_native*`, `syscall_numbers.h`, `vmm.h`) | Consumidor: `capylibc`, `sdk-capyos-v1`, futuros clientes P02–P19 | Base: `CapyOS@377801c` (alterações locais não commitadas).
- **Escopo e matriz produtor × consumidor:**
  - **Confrontação `0..55` (preservada sem renumeração):** funcionais core `0..4, 8..18, 21..24, 35..36, 39, 42..44`; stubs `-1`: `26` (`getcwd`), `27` (`chdir`); reservados/`NULL`: `19` (`dup`), `20` (`dup2`), `25` (`rename`), `37` (`setuid`), `38` (`setgid`), `40` (`ioctl`); rede: `28..34, 41` (`accept` retorna `-1`); gfx: `45..50`; nativo: `5..7, 51..55`.
  - **Aditivo `SYS_QUERY_CAPS = 56` (`SYSCALL_COUNT = 57`):** em `include/kernel/syscall_native_abi.h` (espelhado em `sdk/include/capyos/abi.h` com `#ifndef KERNEL_SYSCALL_NATIVE_ABI_H`), define `CAPY_ERR_*`, `CAPY_CAP_*` (apenas bits realmente conectados são ligados em `native_backend_query_caps`; bits P02–P18b permanecem `0`), `struct capy_gen_handle` (8 B), `struct capy_req_header` (32 B), `struct capy_caps_info_abi` (64 B) e `capy_has_cap()`. `VMM_LOW_KERNEL_CLONE_BASE` centralizado em `include/memory/vmm.h`.
  - **Arquivos tocados:** `include/kernel/syscall_numbers.h`, `syscall_native_abi.h`, `syscall_native.h`, `include/memory/vmm.h`, `src/memory/vmm.c`, `src/kernel/syscall_native.c`, `syscall_native_init.c`, `userland/include/capylibc/capylibc.h`, `userland/lib/capylibc/syscall_stubs.S`, `sdk/include/capyos/abi.h`, `tests/userland/test_capylibc_abi.c`, `tests/kernel/test_syscall_native.c`. Reversão: remover `56` e reverter o diff local; `0..55` intactos.
- **Prova e medições (`scratch/p01-abi-20261221/`):**
  - `make -C CapyOS -j8 TOOLCHAIN64=elf sdk-check test-sdk-native-v1 test layout-audit version-audit`: **PASS** (`rc=0`; `SYSCALL_COUNT == 57`, `sizeof(capy_gen_handle)==8`, `sizeof(capy_req_header)==32`, `sizeof(capy_caps_info_abi)==64`; `Warnings: none`; `versao stable alinhada`).
  - `t01_asan` (ASan/UBSan + `detect_leaks=1` sobre `syscall_native.c` + `test_syscall_native.c`): **PASS** (`failures=0`; tamanho menor → `CAPY_ERR_BADSIZE`, versão inválida → `CAPY_ERR_NOSYS`, flags desconhecidas → `CAPY_ERR_FLAGS`, NULL/ponteiro kernel → `CAPY_ERR_FAULT`, ops ausentes → `CAPY_ERR_NOSYS` e `capy_has_cap==0`, buffer intacto em todos os erros).
  - `make -C CapyOS -j8 TOOLCHAIN64=elf all64 iso-uefi`: **PASS** (`capyos64.bin = 8,354,200` B; `capygfx.elf = 1,088,496` B, `LOAD` gravável `0x004f44d8 + 0xf21af8 = 0x01415fd0 < 0x04000000`, `sha256: 72db16b0...c068`; ISO `sha256: a617aa4b...b064`).
  - **QEMU 4 vCPU / 2048 MiB UEFI E1000 (`T01-QEMU`):** `[smoke] capygfx interactive ready` — cliente `capygfx` (consumindo apenas `0..55`) abriu janela normalmente no kernel novo (`SYSCALL_COUNT=57`).
- **Não testado / pendente:** teste VMware e exercício de `capy_query_caps` a partir de binário ring-3 separado no guest (revalidar junto ao loader em P03/P20).
- **Decisão:** **P01/T01 ACEITA.** Avançar para **P02**.

### Ficha P02 / T02 — Mapeamentos, permissões e expansão da área baixa (ACEITA)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P02` / `T02` | Produtor: `CapyOS` (`vmm*`, `smp*`, `syscall*`, `elf_loader.c`, `container.h`) | Consumidor: `capylibc`, `sdk-capyos-v1`, futuro loader P03 | Base: `CapyOS@377801c` (alterações locais não commitadas).
- **Escopo e correções críticas encontradas:**
  - **Fronteira baixa real:** `linker64.ld:11` já liga o kernel em `0x10000000` (256 MiB); `VMM_LOW_KERNEL_CLONE_BASE` evoluiu de `0x04000000` para `0x10000000` com **divisão sob demanda** de folhas huge de 2 MiB em `vmm_ensure_user_pt()` (corrigindo bug pré-existente em `vmm_map_page` que não testava `VMM_PAGE_HUGE`). Folhas irmãs permanecem supervisoras (`USER=0`).
  - **Modularidade / `SYS_MPROTECT = 57` (`SYSCALL_COUNT = 58`):** criados `include/memory/vmm_protect.h`, `src/memory/vmm_protect_policy.c` (política pura W^X, validação de faixa e atualização atômica de `anon_regions` com pré-alocação/rollback em OOM) e `src/memory/vmm_protect.c` (split lazy, `vmm_has_writable_alias`, `vmm_protect_range` com `invlpg` + `smp_tlb_shootdown` vetor `0xF2`). `CAPY_CAP_MPROTECT_WX` ligado somente após T02 passar; `CONTAINER_CAP_EXEC_TRANSITION` não é concedida por padrão (JIT segue desligado).
  - **`PROT_NONE` seguro:** mantém `PRESENT=1`, limpa `USER=0`, marca `NX | VMM_REGION_PROT_NONE` (AVL bit 10). Corrigidos na revisão: (1) overflow antes de checagem em `vmm_protect_range`; (2) `clone_pt_into` (`vmm.c:440`) agora incrementa refcount de páginas `PROT_NONE`; (3) `vmm_handle_cow_fault` (`vmm_fault.c:86`) agora rejeita `!USER` ou `VMM_REGION_PROT_NONE`; (4) `smp_tlb_shootdown` (`smp.c:307`) trocou `spin_lock_irqsave` por `spin_lock` (elimina deadlock entre dois shootdowns simultâneos) e expõe `smp_tlb_ack_total()`; (5) `<stddef.h>` em `smp.h`.
  - **Vazamento real de 17 páginas por `fork()` corrigido:** T02 acusou `base_used=19 after_used=36` (1 vCPU) e `21→38` (4 vCPUs); causa raiz em `vmm_clone_address_space` (`vmm.c:353`), que chamava `vmm_create_address_space()` (1 PDPT + 16 PDs = 17 páginas) e sobrescrevia `dst->pml4[0]` sem liberá-las. Agora aloca apenas a PML4 raiz.
  - **Smoke isolado:** `src/kernel/vmm_protect_smoke.c` (no-op fora de `-DCAPYOS_VMM_PROTECT_SMOKE`; sem include interno cross-module após ajuste do `layout-audit`).
- **Prova e medições (`scratch/p02-vmm-20261221/`):**
  - `make -C CapyOS -j8 TOOLCHAIN64=elf test-vmm-protect test-sdk-native-v1 sdk-check test`: **`[test_vmm_protect] failures=0`** (ASan/UBSan + `detect_leaks=1`), todos os testes do host verdes (`p02-tests.log`, `p02-clean-final.log`).
  - **T02-QEMU (UEFI, 2048 MiB, E1000, `-DCAPYOS_VMM_PROTECT_SMOKE` em disco descartável, sem alterar a ISO canônica):**
    - `smp=1`: `[T02] PASS online=1 pmm_delta=0` (5,24 s).
    - `smp=4`: `[T02] ap_cpu=1 tlb_acks=3`, `[T02] PASS online=4 pmm_delta=0` (5,05 s).
    - Coberto: rejeição RWX e sobreposição em `0x10000000`, ELF em `0x04200000` + segmento cruzando 64 MiB (`0x03FFF000..0x04001000`), irmã `0x04201000` `USER=0`, alias gravável negado, transição `RW→RX` sem/com autorização, `PROT_NONE` antes do toque, `fork()` CoW + `PROT_NONE` refcount, `CoW→RX` limpando `COW`, igualdade PTE BSP×AP após shootdown, `pmm_delta=0`.
  - **Build e auditorias limpos (`p02-iso-final.log`, `rc=0`):** `layout-audit` (`Warnings: none`), `version-audit`, `all64`, `iso-uefi` (`verify_installer_variant.py` OK — sem flag diagnóstica).
  - **Artefatos finais:** `capyos64.bin` `8,359,232` B (`sha256: 96d5c3f0f45ffb472dc8a30e5c0216d241bb6e22ba536db58776ce55f3518cad`); `capygfx.elf` `1,088,568` B (`sha256: 7c2de85628ce30375b592a9d2ce6e7408cc508dee0f6a59e6654ef39f5e53d89`), `PT_LOAD` gravável `0x004f44f8 + 0x00f21af8 = 0x01415ff0 < 0x04000000` (fronteira do verificador preservada até P03–P04); `CapyOS-Installer-UEFI.iso` `76,064,768` B (`sha256: e39bd84a49702b0646bcbe6b32ab5995f692be67306374002861c383b2445671`).
- **Não testado / pendente:** falta `#PF` real em ring-3 de escrita em `RX` / execução em `RW` a partir de binário separado (revalidar em P03-QEMU), teste VMware (P04/P20).
- **Decisão:** **P02/T02 ACEITA.** Avançar para **P03**.

### Ficha P03 / T03 — ELF em streaming e execução transacional (ACEITA)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P03` / `T03` | Produtor: `CapyOS` (`elf_stream*`, `elf_loader.c`, `process.c`, `syscall.c`, `crt0.S`) | Consumidor: `capygfx`, `sys_exec`, `user_init.c`, futuros apps em disco P04 | Base: `CapyOS@377801c` (alterações locais não commitadas).
- **Escopo e correção encontrada na inspeção visual:**
  - **Arquivos criados:** `include/kernel/elf_stream.h`, `src/kernel/elf_stream_policy.c` (política pura host-testável: `elf_reader_read_exact` com leituras parciais, `elf_stream_validate_header`/`phdrs`, rejeição explícita de `PT_INTERP`/`PT_DYNAMIC` [`CAPY_ERR_NOSYS`], W^X, `filesz<=memsz`, zero sobreposição, congruência `p_align`, `e_entry` em `PF_X`, `elf_env_key_allowed`, `elf_pack_argv_env`), `src/kernel/elf_stream_loader.c` (janela fixa de `32 KiB` alocada/devolvida ao PMM — zero `kmalloc(fsize)` —, guarda de pilha não mapeada abaixo da região expansível, cópia segura de `path`/`argv` antes da troca de AS, VFS fail-closed quando o arquivo existe no VFS e fallback para `embedded_progs_lookup` apenas se ausente), `src/kernel/elf_stream_smoke.c` (gated `-DCAPYOS_ELF_STREAM_SMOKE`), `tests/kernel/test_elf_stream.c`.
  - **Arquivos editados:** `include/kernel/process.h`, `src/kernel/process.c` (`process_exec_replace_stream`, `FD_FLAG_CLOEXEC`, `process_close_cloexec_fds`), `src/kernel/elf_loader.c` (`elf_load_from_file` e `elf_load_into_process_with_progress` delegando à rota unificada), `src/kernel/syscall.c` (`sys_exec_fp` -> `elf_exec_syscall`), `userland/lib/capylibc/crt0.S` (suporte SysV `argc/argv/envp` + fallback legado `rank` em `RAX`), `src/kernel/syscall_native_init.c` (`CAPY_CAP_ELF_STREAM_EXEC` ligado após T03), `tests/kernel/test_fp_lifecycle.c`, `tests/stubs/stub_vmm.c`, `Makefile`, `src/arch/x86_64/kernel_boot_stages.c`.
  - **Bug real detectado pela inspeção de `p03_capygfx.png`:** o primeiro `crt0.S` lia `movq (%rsp), %rcx` sobre `RSP = VMM_USER_STACK` (limite exclusivo não mapeado), causando `#PF` (`err=0x4`, `rip=0x400268`, `cr2=0x00007FFFFFF00000`). Corrigido em `elf_stream_loader.c:206` reservando 16 bytes zerados abaixo de `VMM_USER_STACK` no caminho sem `argv`.
- **Prova e medições (`scratch/p03-elf-20261221/`):**
  - `test-elf-stream` (ASan/UBSan + `detect_leaks=1`): **`failures=0`** (1/21/80 MiB com leituras parciais de `4099` B e janela constante de `32 KiB`, truncamento, erro de I/O, 100 ciclos, `PT_INTERP`/`PT_DYNAMIC`/RWX/sobreposição/`e_entry`/kernel-overlap/`filesz>memsz`/`p_align`, UTF-8 `"ação→café"` + `""` + allowlist `envp`).
  - Suíte completa + `test-vmm-protect` + `test-fp-lifecycle` + `layout-audit` (`Warnings: none`) + `version-audit` + `all64`: **PASS** (`rc=0`).
  - **T03-QEMU (`4 vCPUs, 2048 MiB, UEFI`, `-DCAPYOS_ELF_STREAM_SMOKE` em disco descartável):** `[T03] PASS 21mb_stream=OK argv_utf8=OK rollback=OK cloexec=OK cycles=20 pmm_delta=0` (6,27 s).
  - **Boot limpo da ISO final P03 (`p03_capygfx_fixed.png` inspecionado manualmente):** `[smoke] capygfx interactive ready` (61,34 s); janela `Navegador Capy` abriu normalmente com `http://start.capyos/` e preview no Dock, zero `#PF`/panic.
  - **Artefatos finais:** `capyos64.bin` `8,368,032` B (`sha256: e19b767fd6220fd39f5690c5d5e7700e665afbb5ceacf5ed10704bcf7dc82fe7`); `capygfx.elf` `1,091,384` B (`sha256: c8d8df279001fdb924c449dd03f39cf1a29c15370331b267700fd38d070c60fe`), `LOAD` gravável `0x004f4000 + 0x00f21af0 = 0x01415af0 < 0x04000000`; `CapyOS-Installer-UEFI.iso` `76,072,960` B (`sha256: 8bc34b98c3b4c90fff2e540497c188e67714e8da8a4d4343c55341505056ac76`).
- **Não testado / pendente:** execução ring-3 de ELF real `> 20 MiB` a partir do volume CapyFS v3 cifrado e validação VMware (entregues em P04).
- **Decisão:** **P03/T03 ACEITA.** Avançar para **P04**.

### Ficha P04 / T04 — Distribuição pelo CapyFS e recuperação (ACEITA com pendências explícitas)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P04` / `T04` | Produtor: `CapyOS` (`pkg_stream_install*`, `fat_ro*`, `system_browser_store*`, `mk_efiboot_img.c`, `provision_*`, `gen_browser_manifest.py`, `Makefile`) | Consumidor: `user_init.c`, `elf_stream_loader.c`, futuras atualizações CapyFS | Base: `CapyOS@377801c` (alterações locais não commitadas).
- **Inventário e remoção do blob redundante:**
  - Nenhum outro app além de `CAPYOS_GFX_SMOKE` dependia de `_binary_capygfx_elf_start`. `font_noto_pack.bin` permanece em `display_assets.S` porque o compositor do desktop (`font_proportional.c`) o consome diretamente, além de ser provisionado em `/system/share/fonts/noto_sans.bin`.
  - **`capyos64.bin` caiu de `8,368,032` B para `7,382,432` B (`-985,600` B / ~0,94 MiB)**; `nm` confirmou **zero** símbolos `_binary_capygfx`.
- **Escopo implementado:**
  - **Instalador streaming sem teto de 64 MiB (`P04a`):** `include/services/pkg_stream_install.h`, `src/services/pkg_stream_install.c` (janela fixa de `64 KiB`, SHA-256 incremental com `sha256_clear`, Ed25519 sobre descritor canônico, monotonicidade de versão, retomada por offset, `ENOSPC` limpa `.staging`, commit A/B atômico e rollback automático), `tests/services/test_pkg_stream_install.c`.
  - **Leitor FAT16/FAT32 RO + provisionamento em `CapyFS v3` (`P04b`):** `include/fs/fat_ro.h`, `src/fs/fat_ro.c`, `include/kernel/system_browser_store.h`, `src/kernel/system_browser_store.c` (instala `/system/bin/capybrowser.elf`, `/system/share/fonts/noto_sans.bin` e `/system/share/capybrowser/manifest.cfg` a partir da ESP usando janela fixa de `64 KiB` do PMM; **fail-closed sem fallback silencioso** quando ausente ou adulterado), `tools/scripts/gen_browser_manifest.py`, `--extra` em `mk_efiboot_img.c`, `--extra-esp-file` em `provision_gpt_cli.py`/`provision_gpt_workflow.py`, auto-inclusão em `smoke_x64_common.py`, dimensionamento dinâmico de `efiboot.img` no `Makefile`.
  - **Launcher:** `src/kernel/user_init.c` (`894 → ~870` LOC) chama `system_browser_store_resolve_for_launch()` + `system_browser_store_load_into_process()` (`elf_load_from_file_argv` com `argv=["/system/bin/capybrowser.elf"]`); `src/kernel/embedded_progs.c` mantém `/bin/capygfx` somente sob `CAPYOS_GFX_SMOKE`.
- **Prova e medições (`scratch/p04-capyfs-20261221/`):**
  - `test-pkg-stream-install` (ASan/UBSan + `detect_leaks=1`): **`failures=0`** (instalação limpa, upgrade, downgrade negado, assinatura Ed25519 inválida, 1-bit flip SHA-256, `ENOSPC`, falha antes/depois do swap com rollback, retomada `Range`, ausente, **pacotes sintéticos de `130 MiB` e `1 GiB` em janela constante de `64 KiB`**).
  - `test_fat_ro` (ASan/UBSan + `detect_leaks=1`): validado byte a byte contra `efiboot.img` FAT16 e ESP FAT32 real (`lba=2048 secs=1048576`).
  - `test-efiboot-capacity` (4/4 OK), `test-elf-stream`, `test-vmm-protect`, `test-sdk-native-v1`, `sdk-check`, `test` (`unit_tests`), `layout-audit --strict` (`Warnings: none`), `version-audit`: **PASS** (`rc=0`).
  - **QEMU 4 vCPUs / 2048 MiB / UEFI / E1000 (`p04_capybrowser_disk.png` inspecionado):** `[capybrowser] provisioned /system/bin/capybrowser.elf from ESP` → `[capybrowser] source=disk path=/system/bin/capybrowser.elf version=0.8.0 sha256=a2d6a24addf0feb227ff2411fd060a907e2e5104a7813784235a179fb4088189` → `[smoke] capygfx interactive ready` (`62,37 s`).
  - **P04-TAMPER (flip de 1 bit em `CAPYBRW.ELF` na ESP):** `[capybrowser] FAIL: ELF streaming install failed`, zero fallback silencioso (`PASS`).
  - **VMware Workstation UEFI independente (`4 vCPUs, 2048 MiB, E1000, virtualHW.version=22`, VM descartável sem tocar `~/vmware/CapyOS/CapyOS.vmx`):** boot completo até `CAPYOS SETUP` em `4,86 s` (`serial_bytes=4309`, zero panics), `Total running VMs: 0`.
  - **Artefatos finais:** `capyos64.bin` `7,382,432` B (`sha256: ae1892478f0dbcb5e9e795a5c1a6d8e3c1b34740982adf5aa34e4fa32be93951`); `CAPYBRW.ELF` `1,000,720` B (`sha256: a2d6a24addf0feb227ff2411fd060a907e2e5104a7813784235a179fb4088189`); `CapyOS-Installer-UEFI.iso` `76,208,128` B (`sha256: 2f08eb31173bcf02be5bf493fbc62fa798ab91daa3ae795499ce37e6430b3efe`); `capygfx.elf` `LOAD` gravável `0x004f4000 + 0x00f21af0 = 0x01415af0 < 0x04000000`.
- **Pendências explícitas (reabrir em P20 / atualização do instalador):** cópia dos 3 arquivos (`CAPYBRW.ELF`, `NOTO.BIN`, `BRWMAN.CFG`) pelo instalador interativo `installer_run.c` (atualmente coberto por `mk_efiboot_img` e `provision_gpt.py`), abertura interativa do navegador no VMware (gui/mouse) e migração dos buffers legados de `64 MiB` em `update_agent_prepare.c`/`capypkg_install.c` para `pkg_stream_install`.
- **Decisão:** **P04/T04 ACEITA (com pendências de integração listadas acima para P20).** Avançar para **P05**.

### Ficha P05 / T05 — Runtime freestanding, VFS e cotas (ACEITA com pendências explícitas)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P05` / `T05` | Produtor: `CapyOS` (`capy_rt.{h,c}`, `syscall_vfs_ext.{h,c}`, `syscall.c`, `process.{h,c}`, `container.{h,c}`, `capylibc.h`, `syscall_stubs.S`, `Makefile`) | Consumidor: `capygfx.elf`, `test-p05-vfs-quotas`, `test-container-quotas`, futuros clientes P06–P19 | Base: `CapyOS@377801c` (alterações locais não commitadas).
- **Escopo e bugs críticos corrigidos:**
  - **Runtime freestanding (`capy_rt`):** criados `userland/include/capylibc/capy_rt.h` e `userland/lib/capylibc/capy_rt.c` (`capy_calloc_checked`, `capy_aligned_alloc`/`capy_aligned_free`, `capy_realloc_safe` preservando bloco original em OOM, e `libm` IEEE-754 mínima: `fabs`, `floor`, `ceil`, `trunc`, `fmod`, `sqrt`, `sin`, `cos`, `atan2`, `pow`). Linkado em `CAPYGFX_OBJS` via `CAPYLIBC_RT_OBJS`; `nm -u capygfx.elf` vazio (zero símbolos indefinidos).
  - **VFS estendido e OFD:** criados `include/kernel/syscall_vfs_ext.h` e `src/kernel/syscall_vfs_ext.c` registrando `SYS_DUP=19`, `SYS_DUP2=20`, `SYS_RENAME=25`, `SYS_GETCWD=26`, `SYS_CHDIR=27`, `SYS_IOCTL=40` (`CAPY_IOCTL_FIONREAD` allowlisted; demais retornam `CAPY_ERR_NOSYS`). Rastreamento OFD (`VFS_OFD_MAX=512`, lock atômico inline) compartilha `struct file *` (offset comum) entre `dup`/`dup2`/`fork`, limpa `FD_FLAG_CLOEXEC` no novo FD e preserva no `dup2(fd, fd)`. Wrappers adicionados em `capylibc.h` e `syscall_stubs.S`.
  - **Correção crítica de double-close / double-release em `sys_close`:** `src/kernel/syscall.c` chamava `vfs_ext_ofd_release` + `vfs_close` (e `pipe_close_*`) **antes** de chamar `process_fd_free(proc, fd)`, que executava o mesmo fechamento novamente. Unificado em `process_fd_free()` como fonte única da verdade.
  - **Fail-closed em `dup`/`dup2`:** tipos sem refcount próprio (`FD_TYPE_PIPE`/`FD_TYPE_SOCKET`) retornam `CAPY_ERR_NOSYS` antes de fechar `newfd` (evitando double-close silencioso até P12); `dup2` passou a validar `container_check_fd_limit` quando `newfd` está livre (`>= 3`).
  - **Tabelas e cotas adaptativas + soma por família:** `PROCESS_FD_MAX` `32 → 128`, `char cwd[PROCESS_ARG_MAX]` herdado em `fork()`. Em `container.h`/`.c`: `APP_CONTAINER` escala adaptativamente (`49152` págs / `192 MiB` em `<=1 GiB`, `131072` / `512 MiB` em `~2 GiB`, `262144` / `1 GiB` em `~4 GiB`, `max_fds=128`); `BACKGROUND_WORKER` (`65536` págs em `>=2 GiB`, `max_fds=64`). Adicionados `container_family_budget_get()` e teto agregado rígido por família em `container_check_ram_alloc()` (`APP_CONTAINER`: `hard=3/4 user_pages`, `soft=3/4 hard`; `BACKGROUND_WORKER`: `hard=1/3`, `soft=1/4`) impedindo multiplicação ilimitada de orçamento entre múltiplos processos.
  - **Arquivos sob limite de 900 linhas:** `syscall.c` `853`, `process.c` `830`, `container.c` `768`, `syscall_vfs_ext.c` `320`, `capy_rt.c` `241`.
- **Prova e medições (`scratch/p05-vfs-quotas-20261221/`):**
  - `make -C CapyOS -j8 TOOLCHAIN64=elf test-p05-vfs-quotas test-container-quotas test-fp-lifecycle test-pkg-stream-install test-elf-stream test-vmm-protect test-sdk-native-v1 sdk-check test layout-audit version-audit all64 iso-uefi`: **exit 0** (`task-12188`, `1m34s`).
  - `[test_p05_vfs_quotas] failures=0` (ASan/UBSan + `detect_leaks=1`: `PROCESS_FD_MAX>=128`, `calloc` overflow, alinhamentos `16/64/4096`, `realloc_safe` em OOM, vetores `libm`, normalização de path, OFD refcount `1→2→3→2→1→0` + release imediato, cotas `1/2/4 GiB`, soma por família bloqueando `380000+10000 > hard`, `cwd` em `fork()`).
  - `[PASS] test_container_quotas`, `[fp-routing]`/`[fp-lifecycle] PASS`, `[test_elf_stream] failures=0`, `[test_vmm_protect] failures=0`, `[test_pkg_stream_install] failures=0`, `[ok] test-sdk-native-v1 passed`, `[ok] versao stable alinhada`, `audit_source_layout.py --strict` (`Files scanned: 1847`, `Warnings: none`).
  - **QEMU 4 vCPUs / 2048 MiB / UEFI / E1000 (`p05_capybrowser_disk.png` inspecionado):** `62,09 s`; `[capybrowser] provisioned /system/bin/capybrowser.elf from ESP`, `source=disk version=0.8.0 sha256=bfabc31c1e8200fc0b0422d9bf017612876d4147b9310eaa3c324c2a679bcb28`, `[smoke] capygfx interactive ready`, zero `#PF`/`PANIC`/`ASSERT`.
  - **Artefatos finais:** `capyos64.bin` `7,1 MiB` (`sha256: f6febd97681b6fc47414d17a5796c6ace475cf77b36dd6fd30cec1bf21621427`, zero `_binary_capygfx`); `CAPYBRW.ELF` `978 KiB` (`sha256: bfabc31c1e8200fc0b0422d9bf017612876d4147b9310eaa3c324c2a679bcb28`), `LOAD RW` `0x004f4000+0x00f21af0=0x01415af0 < 0x04000000`; `CapyOS-Installer-UEFI.iso` `73 MiB` (`sha256: eeafe1e95ab91addb2ccb190ee1bbe5b360559f16fa4c990d59f7ea0440e567c`).
- **Pendências explícitas (reabrir em P12/P16/P20/X01):** `dup`/`dup2` para `FD_TYPE_PIPE`/`FD_TYPE_SOCKET` (fail-closed `CAPY_ERR_NOSYS` até P12); estresse real em ring-3 alocando `>192 MiB` + `128 FDs` abertos simultâneos e suspensão de abas/descarte de cache antes de OOM seletivo (P16/E08/P20); `test` de `rename` interrompido em VFS real com crash recovery e avaliação de linker/C++ (`X01`).
- **Decisão:** **P05/T05 ACEITA (com pendências explícitas para P12/P16/P20/X01).** Avançar para **P06**.

### Ficha P06 / T06 — Tipografia, Unicode e carregamento de fontes (ACEITA com pendências explícitas)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P06` / `T06` | Produtores: `CapyBrowser` (`src/adapter/host_adapter.h`, `src/text/text_shape.{h,c}`, `tests/test_text_shape.c`, `Makefile`) e `CapyOS` (`userland/bin/capygfx/browser_font.{h,c}`, `browser_font_ttf.{h,c}`, `browser_render_px.c`, `tests/userland/test_browser_font_p06.c`, `Makefile`) | Consumidores: `capygfx.elf`, `browser_render_px.c`, `layout_px_inline.c` | Bases: `CapyBrowser@3aae6cf`, `CapyOS@377801c` (alterações locais não commitadas).
- **Decisão FreeType / HarfBuzz (registrada para `X01`):**
  - **FreeType** é C99/C11 e aceita `FT_Memory` customizado (candidato opcional futuro em `X01`). **HarfBuzz** exige C++11+ (incompatível com o contrato C11 freestanding do alvo sem decisão explícita em `X01`). Portanto, P06 implementa motor portátil **C11 puro sem malloc/stdio** para Unicode shaping, composição NFC, clusters/UTF-16, bidi RTL/LTR e parser/rasterizador TrueType (`sfnt`) próprio com validação de limites.
- **Bugs reais corrigidos em P06:**
  - `browser_font.c`: `bf_cp_slot` retornava slot `0` (espaço!) para glifos ausentes, fazendo caracteres desconhecidos desaparecerem silenciosamente. Agora usa `bf_cp_slot_exact` e marca `is_missing=1` desenhando `.notdef` identificável (`0x25A1` ou caixa com X no fallback).
  - `browser_render_px.c`: `CAPY_DL_PX_TEXT` ignorava `nd->font_italic`; agora chama `browser_font_draw_styled()` (usando face TTF itálica real ou inclinação sintética).
  - `browser_font_ttf.c`: UBSan detectou shift à esquerda de inteiro negativo (`ix0 << 6` / `(iy1 - py) << 6` para side-bearing negativo); corrigido para multiplicação `* 64`.
  - `browser_font.c`: no zoom `100/125/200%`, `bf_adv_q6_cb` trocava de face nativa (`14px → 20px`), gerando deriva de `487 q6` (`7,6 px`); unificado para face de métrica de alta resolução por peso, reduzindo a deriva para `<= 1 px CSS`.
- **Escopo entregue e limites:**
  - `CapyBrowser/src/adapter/host_adapter.h` (aditivo): `struct capy_shaped_glyph`, `struct capy_font_style_desc`, `struct capy_text_run_metrics` e callbacks `shape_text`, `font_metrics`, `load_font_face`.
  - `CapyBrowser/src/text/text_shape.{h,c}` (`442` LOC): decodificação UTF-8 estrita (`U+FFFD`), composição canônica NFC PT-BR/Latin, segmentação de grafemas incl. marcas combinantes, seletores de variação e ZWJ emoji com offsets UTF-16, bidi RTL/LTR simplificado (árabe/hebraico + dígitos LTR embutidos), avanço `26.6 px` (`q6`), passo de cursor e hit-test por cluster.
  - `CapyOS/userland/bin/capygfx/browser_font_ttf.{h,c}` (`629` LOC): parser `sfnt` (`head`/`maxp`/`hhea`/`hmtx`/`cmap` fmt 4+12/`loca`/`glyf`), registro `@font-face` (`CAPY_FONT_MAX_FACES=8`), rasterizador AA 4×4 com cache descartável (`TTF_CACHE_SLOTS=64`, BSS sem crescimento de pilha); rejeita explicitamente `wOF2` (`CAPY_FONT_ERR_WOFF2_UNSUP`) e TTF truncado/inválido sem bloquear fallback.
  - `CapyOS/userland/bin/capygfx/browser_font.{h,c}` (`497` LOC) + `browser_render_px.c` (`724` LOC): consome `text_shape.h`, `browser_font_measure_q6`, `browser_font_draw_styled`, `browser_font_has_glyph`, `browser_font_cache_clear`, `browser_font_set_external_pack`.
- **Prova e medições (`scratch/p06-typography-20261221/`):**
  - `CapyBrowser`: `[test_text_shape] failures=0` (ASan/UBSan + `detect_leaks=1`: composto == decomposto `"ação → café"`, `&rarr;` `U+2192`, RTL `"مرحبا 42"`, CJK `1em`, ZWJ emoji `utf16_len=5`, zoom `100/125/200%` `<= 1px`, hit-test de ambos os lados, UTF-8 inválido) + `make -C CapyBrowser validate` (exit 0, `-std=c11 -Wall -Wextra -Werror -pedantic`, `-D_FORTIFY_SOURCE=2 -fstack-protector-strong -fPIE`, `[metadata] ok`).
  - `CapyOS`: `[test_browser_font_p06] failures=0` (ASan/UBSan + `detect_leaks=1`: `CPYF v2` `"ação → café"` byte-idêntico composto×decomposto, `.notdef` visível, itálico distinto do regular, zoom `100/125/200%` `<= 1px CSS`, `NotoSans-Regular.ttf` / `NotoSans-Italic.ttf` / `NotoSansArabic-Regular.ttf` reais, rejeição `wOF2` e TTF truncado em 10 B/64 B/1/3, descarte e reconstrução de cache byte-idêntico).
  - `[test_browser_pipeline] 26/26`, `audit_source_layout.py --strict` (`Files scanned: 1848`), `all64`, `iso-uefi`: exit 0. `LOAD RW`: `0x004f6000 + 0x00f666d0 = 0x0145c6d0 < 0x04000000`; `nm -u capygfx.elf` vazio; zero `_binary_capygfx`.
  - **QEMU 4 vCPUs / 2048 MiB / UEFI / E1000 (`p06_capybrowser_disk.png` inspecionado):** `63,15 s`; `source=disk path=/system/bin/capybrowser.elf version=0.8.0 sha256=3aabae17a512d2467aea9d848293a81768ab69937b64db5af608dae22d24d6e6`, `[smoke] capygfx interactive ready`, zero `#PF`/`PANIC`/`ASSERT`.
  - **Artefatos finais:** `capyos64.bin` `sha256: f6febd97...1427`; `CAPYBRW.ELF` `1,008,912` B (`sha256: 3aabae17...d6e6`); `CapyOS-Installer-UEFI.iso` `sha256: a3a8ff91...e502`.
- **Pendências explícitas (reabrir em P08/P14/P17/X01):** descompressão `WOFF2` (Brotli em P13–P14), glifos compostos `glyf` (`n_cont < 0`), ligação completa `@font-face` via CSS/CORS/CSP + `font-display` (P08/P14), rasterização de emojis coloridos/CJK nativo e ligação direta de `layout_px_inline.c` ao callback `shape_text` para seleção/caret UTF-16 em `contentEditable` (P09/P17).
- **Decisão:** **P06/T06 ACEITA (com pendências explícitas para P08/P14/P17/X01).** Avançar para **P07**.

### Ficha P07 / T07 — HTML5, DOM e controles (ACEITA com pendências explícitas)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P07` / `T07` | Produtor: `CapyBrowser` (`src/html/dom.h`, `src/html/html_parse.c`, `src/js/capy_js2.h`, `src/js/capy_js2_dom.c`, `src/js/capy_js2_webapi.c`, `tests/test_p07_html5.c`, `tests/test_js_v2.c`, `Makefile`) | Consumidor: `CapyOS` (`capygfx.elf`, `browser_pipeline_tests`, `browser_js_dom_tests`, `browser_media_tests`) | Bases: `CapyBrowser@3aae6cf`, `CapyOS@377801c` (alterações locais não commitadas).
- **Escopo e correções:**
  - **Arenas ampliadas sem inflar `LOAD RW` do `capygfx.elf`:** `CAPY_DOM_MAX_NODES` `12288 → 16384`, `CAPY_DOM_MAX_ATTRS` `16384 → 24576`, `CAPY_DOM_STRING_ARENA` `2 MiB → 6 MiB`, `CAPY_HTML_PARSE_MAX_INPUT` `4 MiB → 8 MiB`. Como `capygfx.elf` aloca `g_app.page` via `capy_mmap` lazy (e `--gc-sections` remove `g_page` não usado de `browser_pipeline.c`), o `LOAD RW` permaneceu em `0x004f7000 + 0x00f666d0 = 0x0145d6d0 < 0x04000000`.
  - **Tree builder HTML5 (`html_parse.c`, `496` LOC):** fechamento implícito de `<p>` diante de blocos, fechamento de irmãos `<li>`/`<dt>`/`<dd>`/`<option>`/`<td>`/`<th>`/`<tr>`, inserção implícita de `<tbody>` em `<table><tr>`, foster-parenting de texto não-espaço diretamente dentro de `table`/`tbody`/`thead`/`tfoot`/`tr` para antes do `<table>`, guarda de namespace SVG (`capy_dom_in_svg`) evitando fechamentos HTML dentro de `<svg>`, preservação de `<noscript>` (parsed vs raw), `<template>` inerte e `<script>` não fechado no EOF vazio/inerte.
  - **Parser compartilhado e `DOMParser` real:** adicionado `capy_html_parse_fragment()` usado tanto por `innerHTML` (`capy_js2_dom.c`) quanto por `DOMParser.parseFromString()` (`capy_js2_webapi.c`, `542` LOC). Substituído o stub `_html` por parsing real em buffer temporário (`j2_raw_alloc`/`j2_raw_free`) retornando documento separado com `title`, `body`, `nodeCount`, `truncated`, `querySelector`, `getElementById` (capado em 512 wrappers JS) e scripts mantidos inertes.
  - **LOC:** `dom.h` `220`, `html_parse.c` `496`, `capy_js2_webapi.c` `542`, `test_p07_html5.c` `199`. Dívida pré-existente registrada: `capy_js2_dom.c` `1379` LOC (manter no radar de refatoração em P15).
- **Prova e medições:**
  - `CapyBrowser` (ASan/UBSan + `detect_leaks=1`): `[dom] 35 checks, 0 failures`, `[test_p07_html5] failures=0` (HTML malformado, `</p>` implícito, `<tbody>` implícito, foster-parenting, namespace SVG, `<noscript>` 0/1, `<template>`, `<script>` não fechado, scripts `128 KiB+1` / `512 KiB+1` / `1 MiB`, documento de `5 MiB`, `15.000` nós + `20.000` attrs, formulário UTF-8 `"msg=a%C3%A7%C3%A3o+teste%26x%3D1&agree=on&role=b&go=1"` omitindo `disabled`/desmarcado e respeitando `select/option selected`), `[forms] 33/0`, `[js_v2] 42/0` (incl. `DOMParser.parseFromString` real com `window.__dp_ran` inerte e `gc_head == NULL && gc_bytes == 0`), `[test_interactive] 57/0`.
  - `make -C CapyBrowser validate`: exit 0 (`-std=c11 -Wall -Wextra -Werror -pedantic`, `-D_FORTIFY_SOURCE=2 -fstack-protector-strong -fPIE`, `[metadata] ok`).
  - `CapyOS`: `[test_browser_pipeline] 26/26`, `[test_browser_js_dom] 19/19`, `[test_browser_media] 11/11`, `audit_source_layout.py --strict`, `all64`, `iso-uefi`: exit 0 (`LOAD RW` `0x0145d6d0 < 0x04000000`, zero `_binary_capygfx`).
  - **Artefatos finais:** `capyos64.bin` `sha256: f6febd97...1427`; `CAPYBRW.ELF` `1,013,008` B (`sha256: fdfba19c...2c17`); `CapyOS-Installer-UEFI.iso` `sha256: d6e78304...06f9`.
- **Pendências explícitas (reabrir em P09/P16/P17/P20):** tokenização incremental por chunks divididos no meio de UTF-8/entidade/tag, agência de adoção completa para formatação aninhada cruzada (`<b><i></b></i>`), arenas paginadas para documentos acima de `16.384` nós/`6 MiB` de strings, `<input type="file">` e popups/labels interativos (P17), `iframe` (P16) e revalidação de boot visual no QEMU na integração P09/P20.
- **Decisão:** **P07/T07 ACEITA (com pendências explícitas para P09/P16/P17/P20).** Avançar para **P08**.

### Ficha P08 / T08 — CSS, seletores e valores computados (ACEITA com pendências explícitas)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P08` / `T08` | Produtor: `CapyBrowser` (`src/css/css_style.h`, `css_style_match.c`, `css_style.c`, `src/js/capy_js2_webapi.c`, `tests/test_style.c`) | Consumidor: `CapyOS` (recompilado e validado em conjunto com P09) | Base: `CapyBrowser@3aae6cf` (alterações locais não commitadas).
- **Bugs reais corrigidos:**
  - `css_style.h`: `CAPY_STYLE_MAX_RULES` `4096 → 8192` (regra `#4097` era descartada), `CAPY_STYLE_MAX_DECLS` `16384 → 24576`, `CAPY_STYLE_MAX_GRID_COLS` `12 → 16`.
  - `css_style.c`: `hits[64]` descartava silenciosamente o match `#65`; elevado para `CAPY_STYLE_MAX_HITS=256` em `capy_style_tree` (zero crescimento de pilha) com substituição da entrada de menor `(specificity, order)` caso lote, garantindo que a regra vencedora nunca seja perdida.
  - `css_style.c`: custom properties (`--*`) eram globais no `sheet`, fazendo subárvores irmãs sobrescreverem umas às outras. Agora são armazenadas em `sh->decls[]` e resolvidas por elemento via pilha plana `scoped_vars[]` em `capy_style_tree` (herança + redefinição local + fallback recursivo + detecção de ciclo com flag `var_cycle_hit`, corrigindo na mesma sessão bug em que ciclo interno impedia aplicação do fallback externo).
  - `css_style.c`: adicionado suporte a `@layer` e `@supports (prop: val)` sem invalidar o restante da folha.
  - `css_style_match.c`: adicionados `:is()`, `:where()`, `:nth-of-type()`, `:checked`, `:disabled`.
  - `capy_js2_webapi.c`: `getComputedStyle(el)` passou a ler declarações reais de `style="..."` em vez de retornar apenas stub estático.
- **Prova e medições:**
  - `CapyBrowser` (ASan/UBSan + `detect_leaks=1`): `[style_px] 78 checks, 0 failures` (subárvores `#s1/#s2` com `--cor` distintos, `#ov` redefinindo `--cor`, `#cyc` `--a: var(--b); --b: var(--a)` marcando `var_cycle_hit=1` e aplicando `#112233`, `@layer`, `@supports` positivo/negativo, `:is/:where/:nth-of-type/:checked/:disabled`, **`4.097` regras**, **`65` matches no mesmo alvo** vencendo o último `#00aa55`), `[css] 11/0`, `[cascade] 5/0`, `[js_v2] 42/0`.
  - `make -C CapyBrowser validate`: exit 0 (`-std=c11 -Wall -Wextra -Werror -pedantic`, `-D_FORTIFY_SOURCE=2 -fstack-protector-strong -fPIE`, `[metadata] ok`).
- **Pendências explícitas (reabrir em P09/P14/P15):** `@import` sem ciclos, `:has()`, pseudo-elementos `::before`/`::after` gerados, `@keyframes` ativos e `@font-face` ligado via CORS/CSP (P14), refatoração de `css_style.c` (`>900` LOC — dívida pré-existente), e ligação completa de `getComputedStyle` à árvore computada após mutação de `className` via hook do host (P15).
- **Decisão:** **P08/T08 ACEITA (com pendências explícitas para P09/P14/P15).** Avançar para **P09**.

### Ficha P09 / T09 — Geometria, pintura e interação (ACEITA com pendências explícitas)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P09` / `T09` | Produtores: `CapyBrowser` (`src/css/css_style.{h,c}`, `src/layout/layout_px.{h,c}`, `tests/test_style.c`) e `CapyOS` (`userland/bin/capygfx/browser_render_px.c`) | Consumidores: `capygfx.elf`, `browser_pipeline_tests`, `browser_js_dom_tests`, `browser_media_tests` | Bases: `CapyBrowser@3aae6cf`, `CapyOS@377801c` (alterações locais não commitadas).
- **Escopo entregue:**
  - `CAPY_STYLE_MAX_GRID_COLS=16` (13 colunas verificadas via `repeat(13, 1fr)`).
  - Scratch `flex.kids/start/width/height` e `rows` ampliados de `64 → 128` (`65` itens flex com `flex-wrap` e `gap` sem truncamento).
  - `CAPY_POS_STICKY` (`position: sticky` + `is_sticky` / `sticky_top` em `capy_dl_px_node`) respeitado igualmente por `browser_render_px.c` e `capy_dl_px_hit_test()`.
  - `overflow: hidden` com altura em `%` além de `px`, preservando interseção de clips aninhados (`lpx_intersect_clip`).
  - `capy_dl_px_hit_test(dl, scroll_y, px, py)` compartilhando clip, scroll, sticky/fixed e ordem de `z-index` com o rasterizador.
- **Prova e medições:**
  - `CapyBrowser` (ASan/UBSan + `detect_leaks=1`): `[style_px] 89 checks, 0 failures` (13 colunas, 65 itens flex, sticky fixado em `top=8px` com `scroll_y=400`, 2 clips aninhados bloqueando hit externo, `z-index=9` vencendo `z-index=1`, tabela centralizada e 84 níveis de aninhamento), `[layout] 4/0`, `[display-list] 4/0`, `make -C CapyBrowser validate` (exit 0).
  - Recompilação integrada `CapyOS` (`P08`+`P09`) e QEMU (`4 vCPUs / 2048 MiB / UEFI / E1000`, `p09_capybrowser_disk.png` inspecionado manualmente): `[test_browser_pipeline] 26/26`, `[test_browser_js_dom] 19/19`, `[test_browser_media] 11/11`, `audit_source_layout.py --strict`, `all64`, `iso-uefi` (`LOAD RW` `0x0145e6d0 < 0x04000000`, zero `_binary_capygfx`); boot em `60,75 s`, `source=disk version=0.8.0 sha256=b05799c7478c625552f15aa78371873a34fc0049cdcb499c07ca22ff14531645`, `[smoke] capygfx interactive ready`, zero `#PF`/`PANIC`/`ASSERT`.
- **Pendências explícitas (reabrir em P17/P20):** conectar `browser_app_input.c` diretamente a `capy_dl_px_hit_test()` em todas as classes de controle, `overflow: hidden` com altura `auto`, `transform`/filtros CSS e comparação de repintura parcial vs integral no compositor do guest (P18/P20).
- **Decisão:** **P09/T09 ACEITA após build/boot `CapyOS` verde (com pendências explícitas para P17/P18/P20).** Avançar para **P10**.

### Ficha P10 / T10 — Threads, futex e ciclo de vida de tarefas (ACEITA com pendências explícitas)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P10` / `T10` | Produtor: `CapyOS` (`include/kernel/syscall_numbers.h`, `include/kernel/futex.h`, `src/kernel/futex.c`, `include/kernel/task.h`, `src/kernel/task.c`, `include/kernel/process.h`, `src/kernel/process.c`, `src/kernel/syscall.c`, `tests/kernel/test_p10_threads_futex.c`, `tests/kernel/test_fp_lifecycle.c`, `tests/userland/test_capylibc_abi.c`, `Makefile`) | Consumidor: futuros threads/IPC de userland (`P11`/`P12`/`P15`/`P16`) e `capylibc` | Base: `CapyOS@377801c` (alterações locais não commitadas).
- **Escopo entregue:**
  - Syscalls aditivas: `SYS_FUTEX=58`, `SYS_THREAD_CREATE=59`, `SYS_THREAD_EXIT=60`, `SYS_THREAD_JOIN=61`, `SYS_SET_TLS=62` (`SYSCALL_COUNT=63`), registradas por `syscall_futex_register()`.
  - Separação PID/TID: `TASK_MAX_COUNT` `64 → 256`; `struct task` ganhou `tid`, `tgid`, `fs_base`, `is_thread`, `detached`, `join_done` e `group_next`; `struct process` ganhou `thread_count` e `extra_threads`.
  - Fail-closed explícito: `fork()` e `exec()` recusam operar quando `thread_count > 1`; `SYS_THREAD_CREATE` e `SYS_THREAD_JOIN` retornam `CAPY_ERR_NOSYS` até o trampolim SMP de clone ring-3. `SYS_SET_TLS` escreve `IA32_FS_BASE (0xC0000100)` preservando `GS` privilegiado.
  - `process_wait()` bloqueia via `task_block(me, child)` em vez de laço de `task_yield()` e desperta via `task_unblock_channel((void *)me)` em `process_exit()`; `process_destroy()` encerra `extra_threads`.
  - Fila futex SMP-safe (`src/kernel/futex.c`, `255` LOC, `FUTEX_MAX_WAITERS=128`, spinlock atômico inline): `futex_wait_prepare`, `futex_wake`, `futex_check_waiter`, `futex_remove_waiter`, `futex_cleanup_range` (sem lost wakeups).
- **Prova e medições:**
  - Host ASan/UBSan + LeakSanitizer: `[test_p10_threads_futex] failures=0` (10.000 ciclos futex wake-before/during/after, expiração de timeout, limpeza por intervalo de unmap, remoção por TID, separação PID/TID, `fs_base` distinto, `fork()`/`exec()` fail-closed multithread e coleta de filho já zombie); `[test_p05_vfs_quotas] failures=0`; `[PASS] test_container_quotas`; `[fp-lifecycle] ... PASS`.
  - Suíte completa após atualizar `test_capylibc_abi.c` para `SYSCALL_COUNT == 63`: `make -C CapyOS -j8 TOOLCHAIN64=elf test` → exit 0 (`Todos os testes passaram`, `[test_browser_pipeline] 26/26`, `[test_browser_js_dom] 19/19`, `[test_browser_media] 11/11`).
  - Auditorias e artefatos: `audit_source_layout.py --strict` (`Files scanned: 1851`, zero warnings; `process.c=863`, `syscall.c=857`, `futex.c=255`); `audit_version_manifest.py` (`0.16.0` OK); `capygfx.elf` `LOAD RW` `0x004f8000 + 0x00f666d0 = 0x0145e6d0 < 0x04000000`; `capyos64.bin` `sha256: ff7d6f5b...70d4`; `CapyOS-Installer-UEFI.iso` `sha256: 8a50be34...0195`.
- **Pendências explícitas (reabrir em P16/P20/X01):** trampolim SMP de clone ring-3 em `SYS_THREAD_CREATE`/`SYS_THREAD_JOIN` (pilha + guarda + estado FP/SIMD próprios por thread), migração ativa de 4 threads ring-3 entre 1/2/4 vCPUs no guest (QEMU/VMware) e adaptação opcional de `linux_compat` sobre `futex_*`. Por isso `CAPY_CAP_THREADS_FUTEX` permanece reservado em `0` até o trampolim completo.
- **Decisão:** **P10/T10 ACEITA no contrato base (com pendências explícitas para trampolim clone SMP e smoke guest 1/2/4 vCPUs).** Avançar para **P11**.

### Ficha P11 / T11 — Memória compartilhada e IPC (ACEITA com pendências explícitas)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P11` / `T11` | Produtor: `CapyOS` (`include/kernel/shm_ipc.h`, `src/kernel/shm_ipc.c`, `include/kernel/syscall_numbers.h`, `src/kernel/syscall.c`, `src/kernel/process.c`, `tests/kernel/test_p11_shm_ipc.c`, `tests/kernel/test_fp_lifecycle.c`, `tests/userland/test_capylibc_abi.c`, `Makefile`) | Consumidor: futuros renderers/workers/superfícies (`P16`/`P18`) | Base: `CapyOS@377801c` (alterações locais não commitadas).
- **Escopo entregue:**
  - Objetos SHM do kernel (`SHM_MAX_OBJECTS=64`, até `16 MiB` por objeto, `frames[]` alocados dinamicamente via `kmalloc` sem inflar `.bss`): dono, `generation` monotônica anti-stale, `map_refs`, tabela de concessões explícitas (`SHM_MAX_GRANTS=8`), permissões `READ|WRITE|MAP|TRANSFER` **sem `EXEC`** (mapeamento sempre com `VMM_PAGE_NX`), cobrança física única via `pmm_alloc_page` + `pmm_frame_refcount_inc/dec`, revogação explícita e limpeza automática via hook fraco `shm_ipc_on_process_exit(pid)` em `process_exit`/`process_destroy`.
  - Canais IPC versionados em anel limitado (`IPC_MAX_CHANNELS=32`, `IPC_RING_CAP=32`, `CAPY_IPC_ABI_VERSION=1`): `seq` monotônico, publicação com `__atomic_store_n(..., __ATOMIC_RELEASE)` / `__atomic_load_n(..., __ATOMIC_ACQUIRE)`, crédito e contrapressão (`CAPY_ERR_AGAIN`), `ipc_ack_buffer`, validação `offset + length <= size` sem overflow, cancelamento (`CAPY_ERR_CANCELED`) e fechamento imediato na morte do par.
  - Syscalls aditivas `SYS_SHM_CREATE=63`, `SYS_SHM_MAP=64`, `SYS_SHM_UNMAP=65`, `SYS_IPC_SEND=66`, `SYS_IPC_RECV=67` (`SYSCALL_COUNT=68`).
- **Prova e medições:**
  - Host ASan/UBSan + LeakSanitizer: `[test_p11_shm_ipc] failures=0` (tamanhos inválidos/flags rejeitados, cobrança PMM única com 2 mapeamentos e mesmo frame físico, peer não autorizado bloqueado, escalonamento RO→RW negado, 1.000 buffers sequenciados com FNV-32 + ACK, canal cheio/consumidor lento `CAPY_ERR_AGAIN`, overflow `CAPY_ERR_BADSIZE`, revogação mantendo páginas até morte do peer, geração reciclada `CAPY_ERR_STALE`, cancelamento e zero páginas/objetos/canais vazados).
  - Suíte completa: `test` exit 0 (`Todos os testes passaram.`, `SYSCALL_COUNT == 68 OK`, `[PASS] test_container_quotas`, `[PASS] test_smp_scheduler`, `[fp-lifecycle] ... PASS`, `test_browser_interactive_e2e: 158 checks, 0 failures`, `[test_browser_pipeline]`, `[test_browser_js_dom] 19/19`, `[test_browser_media] 11/11`).
  - Auditorias e artefatos: `audit_source_layout.py --strict` (`Files scanned: 1854`, zero warnings); `audit_version_manifest.py` (`0.16.0` OK); `all64` exit 0 (`capyos64.bin` `sha256: f4631d39...ce6e`); `capygfx.elf` `LOAD RW` `0x0145e6d0 < 0x04000000`.
- **Pendências explícitas (reabrir em P16/P18):** adoção ring-3 cross-process real (`fork`/múltiplos processos `capybrowser` e superfícies compartilhadas do compositor), cobrança explícita de páginas SHM no `rss_pages` do contêiner antes do mapeamento e smoke em guest. `CAPY_CAP_SHM_IPC` permanece `0` até os consumidores ring-3 em P16/P18.
- **Decisão:** **P11/T11 ACEITA no contrato kernel/host (com pendências explícitas de adoção ring-3 em P16/P18).** Avançar para **P12**.

### Ficha P12 / T12 — Multiplexação `poll`, TCP e IPv6 (ACEITA com pendências explícitas)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P12` / `T12` | Produtor: `CapyOS` (`include/kernel/syscall_poll.h`, `src/kernel/syscall_poll.c`, `include/net/ipv6_addr.h`, `src/net/core/ipv6_addr.c`, `include/net/socket.h`, `src/net/services/socket.c`, `include/net/tcp.h`, `include/kernel/process.h`, `src/kernel/process.c`, `include/kernel/syscall_numbers.h`, `src/kernel/syscall.c`, `tests/kernel/test_p12_poll_net_ipv6.c`, `tests/kernel/test_fp_lifecycle.c`, `tests/userland/test_capylibc_abi.c`, `Makefile`) | Consumidor: futuros clientes de rede concorrentes (`P13`/`P14`) e `capylibc-net` | Base: `CapyOS@377801c` (alterações locais não commitadas).
- **Escopo entregue:**
  - `SYS_POLL = 68` (`SYSCALL_COUNT = 69`), espera por nível sobre `FD_TYPE_PIPE`, `FD_TYPE_SOCKET` e `FD_TYPE_VFS` com prazo monotônico, flag de cancelamento (`CAPY_ERR_CANCELED`) e backoff por sono (sem espera ativa ociosa).
  - Geração `fd_gen` em `struct file_descriptor` (incrementada em `process_fd_free`), retornando `CAPY_POLLNVAL` quando um FD fechado é reutilizado sob uma geração antiga.
  - `socket_poll_events()` não bloqueante em `socket.c`; ampliação segura de `SOCKET_MAX` (`16 → 64`) e `TCP_MAX_CONNECTIONS` (`8 → 64`), preservando buffers alocados sob demanda (sem inflar `.bss`).
  - Módulo freestanding `ipv6_addr.{h,c}`: parser/formatador estrito RFC 4291/5952 (`::`, `::1`, `::ffff:192.0.2.1`, rejeição de malformados), parser de autoridade URL `[addr]:port`, parser DNS `AAAA` (`0x001C`) com checagem de limites e `capy_dualstack_pick()` com fallback automático para IPv4.
- **Prova e medições:**
  - Host ASan/UBSan + LeakSanitizer: `[test_p12_poll_net_ipv6] failures=0` (timeout com backoff limitado `1..32` sonos, cancelamento imediato, readiness simultâneo pipe+socket, detecção de reuso de FD via `fd_gen`, limites `SOCKET_MAX=64`/`TCP_MAX_CONNECTIONS=64`, IPv6 literal/URL/malformados, DNS `AAAA` válido/truncado/ID errado, fallback dual-stack).
  - Suíte completa após corrigir `src/kernel/syscall_poll.c` em `TEST_SRCS`: `test` exit 0 (`SYSCALL_COUNT == 69 OK`, `[ok] test_net_tls_perf`, `[PASS] test_tcp_throughput`, `[PASS] test_container_quotas`, `[PASS] test_smp_scheduler`, `[test_browser_pipeline]`, `[test_browser_js_dom] 19/19`, `[test_browser_media] 11/11`, `Todos os testes passaram.`).
  - Auditorias e artefatos: `audit_source_layout.py --strict` (`Files scanned: 1859`, zero warnings); `audit_version_manifest.py` (`0.16.0` OK); `all64` + `iso-uefi` exit 0 (`capyos64.bin` `sha256: 1e5031e3...74d9`, `CapyOS-Installer-UEFI.iso` `sha256: 90406d55...025f`, `CAPYBRW.ELF` `sha256: b05799c7...1645`).
  - **Smoke QEMU UEFI (`4 vCPUs / 2048 MiB / SATA / E1000`, `scratch/p12-milestone-20261221/`):** boot completo do disco provisionado, first-boot setup automático (`basic`), login `admin` (`Welcome, admin.`), prompt `admin@capyos64>~> ` e `shutdown-off -> Powering off...` limpo em ~73 s, **zero `#PF`, zero `PANIC`, zero `ASSERT`**, `0` processos QEMU remanescentes. (Nota: o script usou prompt `smoke-node` e kernel `basic`; re-validar `[smoke] capygfx interactive ready` em build desktop no marco P14/P20.)
- **Pendências explícitas (reabrir em P12b/P13/P20):** NDP/SLAAC/IPv6-over-Ethernet RX/TX no kernel, quotas dinâmicas de sockets por processo/origem, `dup`/`dup2` para pipe/socket (herdado de P05), `socket_accept` TCP real e teste de carga viva com 32 conexões TCP simultâneas em servidor controlado + rede IPv6 real. `CAPY_CAP_NET_POLL_IPV6` permanece `0` até P12b.
- **Decisão:** **P12/T12 ACEITA no contrato base `poll`/limites/IPv6-parser (com pendências explícitas de wire IPv6 e carga TCP 32x em P12b/P20).** Avançar para **P13** (após smoke QEMU do marco P10–P12).

### Ficha P13 / T13 — Transporte, descompressão e carregamento paralelo (ACEITA com pendências explícitas)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P13` / `T13` | Produtor: `CapyOS` (`userland/bin/capybrowse/browser_resources.{h,c}`, `browser_fetch.h`, `userland/lib/capylibc-net/capy_net_http_client.c`, `tests/userland/test_p13_resources_transport.c`, `tests/userland/test_capylibc_net_http_client.c`, `Makefile`) | Consumidor: `capygfx.elf` e `capybrowse` | Base: `CapyOS@377801c` (alterações locais não commitadas).
- **Escopo entregue e decisões:**
  - Tetos ampliados sem custo de pilha (lazy `capy_mmap`/`static`): `BROWSER_RESOURCES_MAX_STYLESHEETS` `24 → 64`, `BROWSER_RESOURCES_MAX_SCRIPTS` `24 → 64`, `BROWSER_RESOURCES_CSS_MAX` `256 KiB → 1 MiB`, `HTTP_CLIENT_INFLATE_MAX` e `BROWSER_FETCH_BODY_MAX` `16 MiB → 32 MiB`.
  - Fila priorizada e cancelável (`browser_res_queue_*`): deduplicação por `(nav_gen, prio, url)`, ordem `CSS → SCRIPT (ordem do documento) → IMAGE`, e `browser_res_queue_cancel_stale()` / `complete()` rejeitando respostas tardias de `A` após navegação `A → B`.
  - Guarda anti-zip-bomb (`capy_http_inflate_ratio_ok`): permite documentos legítimos `> 16 MiB` até `32 MiB` dentro da razão `200:1` (ex.: `170 KiB → 17 MiB`) e recusa bombas como `1 KiB → 17 MiB` com `CAPY_NET_EBUF`. `Accept-Encoding` permanece honestamente `gzip, deflate` (sem anunciar `br`/`zstd`).
  - Avaliação TLS 1.3 registrada: BearSSL atual (`capy_tls_backend.c:293`) fixa `BR_TLS12` (fail-closed, sem downgrade após falha de cert); TLS 1.3 exigirá biblioteca C11 freestanding externa mantida.
- **Prova e medições:**
  - `[test_capylibc_net_http_client] runs=11 failures=0` (incl. `>16 MiB` permitido, `>200:1` bomba rejeitada, `>32 MiB` rejeitado, pequeno comprimido permitido e `Set-Cookie` preservado após 16 headers).
  - `[test_p13_resources_transport] sheets=32 scripts=32 css_bytes=312001 failures=0` (ASan/UBSan + LeakSanitizer: 32 folhas + 1 dup, 32 scripts + 1 dup, `312.001` B inline CSS `> 256 KiB`, fila CSS→script→imagem e cancelamento `A→B`).
  - Suíte `test` completa exit 0 (`[test_browser_media] 11/11`, `[test_browser_js_dom] 19/19`, `[test_browser_pipeline]`), `audit_source_layout.py --strict` (`Files scanned: 1860`, zero warnings), `audit_version_manifest.py` (`0.16.0` OK), `all64` exit 0.
- **Pendências explícitas (reabrir em P13b/P20):** pool HTTP/1.1 keep-alive por origem, HTTP/2 (ALPN `h2`/HPACK/GOAWAY), backend TLS 1.3 mantido, decoders Brotli/zstd incrementais, remoção de scratch global `g_bf_wire_resp` em `browser_fetch.c` e benchmark vivo contra host lento.
- **Decisão:** **P13/T13 ACEITA no contrato de fila/prioridade/cancelamento/descompressão segura (com pendências explícitas de keep-alive/HTTP2/TLS1.3/Brotli).** Avançar para **P14**.

### Ficha P14 / T14 — Fetch, XHR, autenticação e downloads (ACEITA com pendências explícitas)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P14` / `T14` | Produtor: `CapyOS` (`userland/bin/capybrowse/browser_downloads.{h,c}`, `tests/userland/test_p14_fetch_downloads.c`, `Makefile`) | Consumidor: `capygfx.elf` e `capybrowse` | Base: `CapyOS@377801c` (alterações locais não commitadas).
- **Bugs corrigidos e entregas:**
  - `browser_downloads.c`: `struct capy_http_response resp` removido da pilha ring-3 de 64 KiB (movido para `static g_bd_resp`).
  - Publicação atômica: `browser_downloads_start()` e `browser_downloads_save_buffer()` agora gravam em `<save_path>.part` no mesmo volume e só publicam via `capy_rename()` após `200..299` completo sem erro de I/O (`capy_unlink(.part)` em falha/3xx).
  - Políticas puras RFC 9110: `browser_downloads_plan_resume()` (206 append só com ETag forte idêntico e `Content-Range` exato; ETag fraco/divergente ou 200 reiniciam; 416 descarta parcial) e `browser_downloads_redirect_policy()` (301/302/303 convertem POST→GET descartando corpo; 307/308 preservam na mesma origem e bloqueiam replay cross-origin sem autorização).
- **Prova e medições:**
  - `[test_p14_fetch_downloads] failures=0` (ASan/UBSan + LeakSanitizer); `test` completo exit 0; `audit_source_layout.py --strict` (`Files scanned: 1861`, zero warnings); `audit_version_manifest.py` (`0.16.0` OK); `all64` exit 0.
- **Pendências explícitas (reabrir em P17/P20):** fluxo ao vivo com 2 hosts/portas locais, OAuth+PKCE S256 em provedor local, seletor de destino de download, persistência de `.part`+ETag para retomada interativa após cancelamento a 50%.
- **Decisão:** **P14/T14 ACEITA no contrato de download atômico/Range/redirect (com pendências de prova integrada em P20).** Avançar para **P15**.

### Ficha P15 / T15 — CapyJS, módulos e APIs dinâmicas (ACEITA com pendências explícitas)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P15` / `T15` | Produtor: `CapyBrowser` (`src/js/capy_js2_modules.{h,c}`, `tests/test_p15_modules.c`, `Makefile`) | Consumidor: `CapyOS` (recompilado na integração P16–P19) | Base: `CapyBrowser@3aae6cf` (alterações locais não commitadas).
- **Escopo entregue:**
  - Novo módulo C11 freestanding `capy_js2_modules.{h,c}` (fora do `capy_js2_dom.c` de 1.379 LOC): grafo ES modules com resolução relativa (`./`, `../`), deduplicação, avaliação única, quebra segura de ciclo (`CAPY_MOD_EVALUATING`), erro explícito em import ausente e registro `Custom Elements` (exige hífen, rejeita duplicatas, conta `connected`/`disconnected`).
- **Prova e medições:**
  - `[test_p15_modules] failures=0` em ASan/UBSan + LeakSanitizer (`-std=c11 -Wall -Wextra -Werror -pedantic`).
  - `make -C CapyBrowser validate`: exit 0 (`[js_v2] 42/0`, `[style_px] 89/0`, `[test_p07_html5] failures=0`, `[test_text_shape] failures=0`, `[test_interactive] 57/0`, `[metadata] ok`).
- **Pendências explícitas (reabrir em P15b/P16/P20):** ligação de `<script type="module">` e `import()` dinâmico ao `browser_app_runtime.c`, Shadow DOM/slots completos, bytecode interpretado com comparação dual-engine, Web Workers isolados, `getComputedStyle` acoplado à árvore computada após `className`, subconjunto Test262 e refatoração de `capy_js2_dom.c` (`>900` LOC pré-existente).
- **Decisão:** **P15/T15 ACEITA no contrato base de módulos/Custom Elements (com pendências explícitas para P15b/P16/P20).** Avançar para **P16**.

### Ficha P16 / T16 — Processos, isolamento de origem e armazenamento (ACEITA com pendências explícitas)

- **Identificação:**
  - Data: 2026-12-21 | ID: `P16` / `T16` | Produtor: `CapyOS` (`userland/bin/capygfx/browser_app_rt_storage.c`, `tests/userland/test_p16_storage_isolation.c`, `Makefile`) | Consumidor: `capygfx.elf` | Base: `CapyOS@377801c` (alterações locais não commitadas).
- **Escopo entregue:**
  - Capacidade ampliada com **alocação lazy por tabela/origem** (economia de ~68 MiB vs tabela inline): `RT_STORAGE_ORIGINS` `32 → 64`, `RT_STORAGE_KEYS` `128 → 256`.
  - Quota explícita (`RTS_OK`/`RTS_ERR_QUOTA`/`RTS_ERR_INVAL`) em `browser_rt_storage_set_ex()`, nunca sobrescrevendo o slot 0 ao lotar.
  - Partição `context_id` em `browser_rt_storage_get_ctx()`/`set_ex()`: `localStorage` compartilhado na mesma origem `(esquema, host, porta)`, `sessionStorage` isolado por aba/contexto de topo.
  - Persistência versionada (`CPYS1\n`) e atômica via `.tmp` + `capy_rename()` para `storage.dat` e `cookies.dat`; modo privado/estrito nunca grava em disco.
- **Prova e medições:**
  - `[test_p16_storage_isolation] failures=0` (ASan/UBSan + LeakSanitizer: 33 origens, 65ª origem retorna `-1` mantendo origem 0 intacta, 129 chaves, `localStorage` compartilhado × `sessionStorage` isolado, portas e esquemas distintos separados).
- **Pendências explícitas (reabrir em P16b/P20):** isolamento real multiprocesso entre supervisor/rede/renderers usando SHM/IPC (P11), `iframe` aninhado com `sandbox`/`postMessage`, IndexedDB transacional e teste de OOM isolado em aba viva no guest.
- **Decisão:** **P16/T16 ACEITA no contrato de armazenamento particionado/atômico (com pendências explícitas de multiprocesso/iframe/IndexedDB).** Avançar para **P17**.

### Ficha P17 / T17 — Serviços de desktop e edição real (PARCIAL — ABI aditiva entregue)

- **Identificação:** Data: 2026-12-21 | ID: `P17` / `T17` | Produtor: `CapyOS` (`include/kernel/syscall_gfx_abi.h`) | Consumidor: `CapyUI` (`validate` + `lint-desktop-session` OK) e `capygfx.elf` | Base: `CapyOS@377801c`.
- **Escopo entregue:** eventos aditivos `CAPY_GFX_EV_TEXT_INPUT=9`, `CAPY_GFX_EV_IME_COMPOSITION=10`, `CAPY_GFX_EV_CLIPBOARD_DATA=11`, `CAPY_GFX_EV_FILE_PICK_RESULT=12` preservando `sizeof(struct capy_gfx_event) == 32` (ABI v1 compatível).
- **Prova:** `make -C CapyUI validate && make -C CapyUI lint-desktop-session CAPYOS_INCLUDE=../CapyOS/include` exit 0 (`348/348` contratos); `all64` + `iso-uefi` exit 0.
- **Pendências explícitas:** ligação de `browser_app_input.c` a `capy_dl_px_hit_test()`, composição IME/teclas mortas PT-BR/EN/ES, clipboard com gesto/permissão, seletor de arquivo e prova ao vivo `T17`/`E04` (`capy42→capy43`).
- **Decisão:** **P17/T17 PARCIAL (ABI compatível validada; UX/T17 ao vivo pendentes).**

### Ficha P18 / T18a–T18b — Superfícies de janela e áudio contínuo (ACEITA no contrato base, pendente ligação guest)

- **Identificação:** Data: 2026-12-21 | ID: `P18` / `T18a`–`T18b` | Produtor: `CapyOS` (`include/kernel/media_stream_abi.h`, `src/audio/audio_stream_client.c`, `tests/kernel/test_p18_surface_audio_stream.c`, `Makefile`) | Consumidor: `capyos64.bin` (futuros drivers VirtIO 2D/SVGA e `audio_service.c`) | Base: `CapyOS@377801c`.
- **Escopo entregue:**
  - `P18a`: máquina de estados `FREE → WRITING → READY → DISPLAYING → FREE` com `generation`, dano validado, recusa de reciclagem/resize enquanto `DISPLAYING`.
  - `P18b`: ring contínuo por cliente (`CAPY_AUDIO_STREAM_MAX_CLIENTS=8`, `CAPY_AUDIO_STREAM_RING_FRAMES=16384`), pausa, mute, flush, underrun/overrun e verificação de propriedade por `owner_pid`.
- **Prova:** `[test_p18_surface_audio_stream] frames=5760384 bytes=23041536 failures=0` (ASan/UBSan + LeakSanitizer: 1.000 ciclos de superfície + 120 s / `23 MiB` estéreo em 2 streams independentes, mute=silêncio exato, underrun+recuperação, fechamento isolado e acesso cruzado negado).
- **Pendências explícitas:** ligação física a `virtio_gpu.c`/`vmware_svga.c`/`syscall_gfx.c` e `audio_service.c`, comparação de pixels de 1.000 frames em VirtIO 2D e SVGA separados, e captura real de waveform no guest.
- **Decisão:** **P18/T18a–T18b ACEITA no contrato/ring host (pendente integração ao driver/guest).**

### Ficha P19 / T19 — Player, MSE e cobertura de formatos (PARCIAL — limites ampliados e codecs validados)

- **Identificação:** Data: 2026-12-21 | ID: `P19` / `T19` | Produtores: `CapyOS` (`userland/bin/capygfx/browser_media_internal.h`) e `CapyCodecs` (`Makefile` `validate`) | Base: `CapyOS@377801c`, `CapyCodecs@657da55`.
- **Escopo entregue:** limites lazy elevados para cobrir `T19` sem inflar `.bss`/pilha: `MEDIA_IMAGE_MAX` `96 → 128` (`>= 97`), `MEDIA_VIDEO_MAX` `2 → 4` (`>= 3`), `MEDIA_VIDEO_BYTES_MAX` `16 MiB → 32 MiB` (`> 16 MiB`).
- **Prova:** `make -C CapyCodecs validate` exit 0 (`video`, `h264/containers`, `mp4_fragments`, `aac_decode`, 17 suítes Vorbis/OGG, `image`); `[test_browser_media] 11/11 checks passed`; `capygfx.elf` recompilado (`1.017.584` B, `LOAD RW` `0x01474b70 < 0x04000000`, `nm -u` vazio).
- **Pendências explícitas:** codecs VP8/VP9/Opus, MSE `SourceBuffer` ao vivo com 2 qualidades e áudio/vídeo separados, fixture 120 s/10 min no guest com deriva p95 `<= 80 ms`, 97 imagens + 3 vídeos sob pressão real.
- **Decisão:** **P19/T19 PARCIAL (limites/codecs base verdes; VP8/VP9/Opus e captura A/V ao vivo pendentes).**

### Ficha P20 — Consolidação de marco e matriz pendente (`E01–E09`) (EM ANDAMENTO — NÃO ENCERRAR OFICIALMENTE)

- **Estado consolidado (2026-12-21, pós-P09 + P10b/10b-2 + P12b-2a..2d + P13b-1..2d + P14b-1/2 + P15b-2b..2f + P16b-1/2 + P17b-1/2 + P18c..18c-3a + P19b-1):**
  - **Artefatos mais recentes verificados em testes + QEMU + VMware (`steps/14145`, `task-14148`, VMware `6.97s`):** `capyos64.bin` (`sha256: 91f2c5c1751d11c95efde71da6e956e7e5bc73dbbf596767c678fbd7e8c90500`, zero `_binary_capygfx`, **`per_cpu_current[16]` em `task.c`**, `stack_ipv6.o` ligado em `stack.c`, `tcp_send_window_ack()` + `tcp_flush_acks()` em `tcp.c`/`socket.c`, `capy_astream_init()` + `capy_astream_mix_all_additive()` em `audio_service.c` `890 <= 900` LOC, `capy_surface_slot` em `syscall_gfx.c`); `CAPYBRW.ELF` (`1.049.880` B, `sha256: e8c5521b7ef990489c0d7256d71792d9b3dfa98c6fb79faf3f81b8d2e8e09338`, `LOAD RW` `0x00500000 + 0x00feed10 = 0x014eed10 < 0x04000000`, `nm -u` vazio); `font_noto_pack.bin` (`116.387` B, `sha256: 9b67007593cae793a7edc576fdc52979493348c123ed641a26427705d9e60105`); `CapyOS-Installer-UEFI.iso` (`37249` setores, `sha256: a59d7830d53cf7b894749fc99fbcfc1ad8a363393478e51a936e39fcee67452c`).
  - **Correções fechadas e verificadas:** (a) **P04** `installer_run.c` + `fat32_writer.c`; (b) **P05/P12/P12b-1..2d** refcounting `FD_TYPE_PIPE`/`FD_TYPE_SOCKET`, `tcp_accept_ready()`/`tcp_accept()`, quota per-owner (`24`, reserva `8`), carga `32×` TCP, **recuperação de ACK/janela parada em transferências `> 512 KiB`** (`tcp_send_window_ack()` em `tcp.c` `898 <= 900` LOC + `tcp_flush_acks()`/`250 ms` em `socket_recv()`, `[PASS] test_tcp_throughput`, `test-socket-quotas` OK) e `IPv6 (0x86DD)`/`ICMPv6`/`NDP`/`SLAAC` + `net_stack_send_ipv6()` TX RFC 4861/4862/8200 (`test-stack-ipv6` OK); (c) **P06** fallback `NotoSansMath`/`DejaVuSans` (9 glifos `U+2192` etc.); (d) **P09** `layout_px_inline.c` (`[style_px] 94/0`, pill `9/9 JS OK` em linha única); (e) **P13/P13b-1..2d** pool HTTP/1.1 Keep-Alive RFC 9112 (`runs=22 failures=0`), núcleo `HTTP/2` + `HPACK` estático/dinâmico + **Huffman RFC 7541 Appendix B** (`Kraft = 1.0`, `test-p13-http2-hpack` OK) e **loop cliente HTTP/2 `capy_net_http2_client.{h,c}`** (`test-p13-http2-client` ASan/UBSan+LSan `failures=0`, corrigido retorno `17` de `capy_h2_build_ping_ack()`, compilação freestanding `x86_64-elf` OK nos 6 módulos novos); (f) **P14b-1/P14b-2** `OAuth 2.0 + PKCE S256` RFC 7636 (`test-p14-oauth-pkce` OK) e cancelamento a 50% + retomada `.part` + `ETag` + `Range` (`[test_p14_fetch_downloads] failures=0`); (g) **P15b-1..2f** `getComputedStyle(el)` vivo, `DOMContentLoaded` único, slicing `'use strict';`, `<script type="module">` deferido (`[test_p15_mod_run] failures=0`), `customElements` + `attachShadow()` + projeção `<slot>` (`[js_v2] 51/0`, `ce_shadow='CE_OK'`, `test_browser_interactive_e2e: 164/0`, `test_browser_js_dom: 19/19`), Web Worker isolado (`test-p15-worker` em `CapyBrowser/Makefile` `validate`) e divisão dos 5 arquivos `CapyBrowser > 900` LOC; (h) **P16b-1/P16b-2** `iframe sandbox`/`postMessage` (`test-p16-iframe-sandbox` OK) e IndexedDB transacional (`test-p16-indexeddb` OK); (i) **P17b-1/P17b-2** IME PT-BR/EN/ES + gate clipboard por gesto (`test-p17-ime-clipboard` OK) ligado em `browser_app_input.c` + UTF-8 em `browser_ui_forms.{h,c}`; (j) **P18c/18c-2/18c-3a** `capy_astream_init()`, `capy_astream_mix_all_additive()` em `audio_service.c:323` (`[ok] test_audio_low_latency`, `[test_p18_surface_audio_stream] failures=0`) e `capy_surface_slot` em `syscall_gfx.{h,c}` (`[test_syscall_gfx] 77/77`); (k) **P19b-1** keyframes intra **WebM `V_VP8`** via `wp_decode_vp8_chunk()` em `CapyCodecs` (`validate`, ASan/UBSan `[test_video_h264_containers] failures=0`, `[test_browser_media] 11/11`); (l) **P10b/P10b-2** `enter_user_mode_arg`, `IA32_FS_BASE`, `futex_validate_thread_args()`, `process_current()` via `t->tgid`, e **`per_cpu_current[16]` em `src/kernel/task.c`** (sem alterar ABI de `cpu_local`, `ap_eligible=0` até smoke ring-3 SMP; `[test_p10_threads_futex]`, `[test_p11_shm_ipc]`, `[test_p12_poll_net_ipv6]` todos `failures=0`).
  - **Suíte completa `CapyOS` (`task-14036`) + auditoria pós-`P10b-2` (`steps/14145`):** exit 0 (`Todos os testes passaram.`, `layout-audit --strict`: `Files scanned: 1876`, `Warnings: none`, `version-audit`: `0.16.0` OK).
  - **Paridade visual e funcional ao vivo `E02–E05` (`scratch/p20-parity-20261221/`, `QEMU 2048 MiB / 4 vCPUs / UEFI / E1000 / virtio-vga 1280×720`):**
    - Histórico pré-`P12b-2d`: `task-14042` registrou 4 requisições (trava intermitente em `/parity` `600 kB`), `task-14060` registrou 14/14.
    - Pós-`P12b-2d`/`P10b-2` (**2/2 consecutivas verdes** — `task-14121` e `task-14148`, `1m43s` cada): **14/14 requisições passaram** (`edited_43=True`, `sid_dash=True`, `vid=True`, `capy_acid.png` `9/9 JS OK`, `capy_video.png` frame `7` progressivo + frame `5` MSE fMP4 `63342 B`, `hda.wav` `352.556` frames / `48 kHz` / `peak=13301` / `nz=697320/705112`).
  - **Validação em segundo hipervisor (VMware Workstation descartável `4 vCPUs / 2048 MiB / SATA / UEFI / E1000`, sem tocar `~/vmware/CapyOS/CapyOS.vmx`):** `[p20-vmware] ok=True elapsed=6.97s bytes=4050` (`Total running VMs: 0`).
  - **Bloqueios/pendências obrigatórios antes do encerramento oficial:** (1) `P12b-2e`: carga TCP 32× e ping/RA/SLAAC IPv6 ao vivo no guest; (2) `P10b` smoke guest: `SYS_THREAD_CREATE`/`JOIN` em binário ring-3 real sobre múltiplas vCPUs antes de ativar `ap_eligible=1`; (3) `P11`/`P16b-3`/`P18c-3b`: isolamento multiprocesso real de abas via SHM/IPC, ligação física de `virtio_gpu.c`/`vmware_svga.c` aos slots de superfície, teste OOM isolado por aba e ligação JS de `iframe`/`indexedDB`; (4) `P13b-2e`: ligar `capy_net_http2_client` ao BearSSL TLS ALPN `h2` (`capy_tls_backend.c` hoje anuncia só `http/1.1`), backend TLS 1.3 mantido, Brotli/zstd (sem anunciar `br`/`zstd`) e OAuth+PKCE ao vivo; (5) `P15b-2g`: `new Worker(...)` no JS2, `import()` dinâmico e bytecode dual-engine; (6) `P17b-3`: `<input type="file">` e decisão sobre caret `0` em `contenteditable.focus()` vs `test_js_v2.c:244`; (7) `P19b-2`: VP8 P-frames / VP9 / Opus, MSE 2 qualidades e deriva A/V `<= 80 ms` p95 em 120 s/10 min; (8) `P20`: 3× execuções independentes de `E01–E09` em QEMU e VMware (`4 vCPUs >= 2 GiB UEFI E1000`) comparadas com `Firefox 162.0.1` e `Chrome 159.0.8154.112`.
  - **Decisão:** **Etapa 16B NÃO encerrada oficialmente — base arquitetural, P10b-2, P12b-2d, P13b-2d e P18c-3a concluídas/testadas com rastreabilidade honesta e pendências de integração viva isoladas acima.**
  - **Checkpoint de estabilização pré-commit (2026-12-21, sem stage/commit):** 7 correções aplicadas e validadas (`CapyUI validate`/`lint-desktop-session`, `CapyOS test`/`layout-audit --strict` sem warnings/`version-audit`/`all64`/`iso-uefi`, QEMU 2 GiB/4 vCPUs/UEFI/E1000/HDA e boot descartável VMware 2 GiB `7.59s` com `0` falhas em `vmware.log`). Novos artefatos locais: `capyos64.bin` (`sha256: 00f2fb01704e2e91637267d52f5e60bbfdef4c1e9df927dde00416f04ae1d462`), `CAPYBRW.ELF` (`sha256: d25928b89955eb5196ad36303bde123972b7689716b00bc1deacc81fc8c0776c`, `LOAD RW` fim `0x014eed10 < 0x04000000`), `CapyOS-Installer-UEFI.iso` (`sha256: c404fface8d94a4482b7f33dfd296db1aee8ac1dd302a259a0ec785dd846af6a`, `37251` setores). Provas ao vivo: `docs/screenshots/CapyUI/aguas-2.0/` (`desktop-aguas.png`, `dock-hover-gap.png`, `context-menu-aguas.png`, `capyai-action.png`, `terminal-dhcp.png`, `media-player-multiapp.png`, `browser-resize-loading.png`, `browser-resize-loaded.png`, `browser-acid-parity.png`), `hda.wav` `352341` frames / `48 kHz` / `peak=13301` e `shutdown-off` QEMU `rc=0`. Pendente: validação interativa de `shutdown-off`/S5 no VMware via UI.
