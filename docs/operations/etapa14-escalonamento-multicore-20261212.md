# Escalonamento multicore e responsividade

O kernel mantém filas por CPU, distribui novos trabalhos pela fila de AP menos
carregada e permite que um AP ocioso retire trabalho pronto da fila mais longa.
O timer local interrompe o trabalho a cada 10 ms. O contexto só volta a ficar
disponível depois que o despachante anterior salva a pilha e o estado x87/SSE.
O comando `print-cpus` informa trabalhos concluídos e fatias Ring-3 por CPU.

O navegador e seus descendentes podem executar em Ring-3 nos APs. A transição
de volta ao BSP acontece antes de executar uma chamada de sistema ou tratar
uma exceção do usuário. A conclusão da transferência é publicada depois da
troca de CR3. Isso mantém a mutação de processos, páginas, VFS, rede e janelas
sob a mesma CPU. A expansão da pilha e a escrita copy-on-write após `fork`
também exercitam o retorno ao BSP no teste. O desktop e os aplicativos
embutidos no CapyUI ainda executam no BSP.

O Media Player usa uma tarefa de fundo para a leitura com a identidade do
usuário e entrega a decodificação WAV/OGG ao pool de APs. Parar, fechar ou
substituir uma faixa cancela seu pedido. O cursor salva os pixels da tela e
se move durante a composição, a cópia de faixas do framebuffer e a carga do
ELF do navegador. O loop do desktop limita o lote de teclas por quadro e
GPU, USB e atualizações passam pelo executor de serviços.

## QEMU e VMware com quatro vCPUs

O teste abre os dez itens do menu e verifica nove janelas visíveis. O marcador
do navegador confirma a décima janela, o layout, a rasterização e a apresentação
de um documento HTML/CSS local com 1.200 parágrafos enquanto três processos
Ring-3 disputam CPU. O teste do Media Player verifica quadros durante o
carregamento, níveis de áudio e progresso nas duas faixas, além do EOF.
A medição do cursor cobre a abertura dos apps, a página e a playlist.

| Hypervisor | Trabalhos de kernel por CPU | Migrações | Fatias Ring-3 nos APs 1–3 | Atualizações do cursor | Maior intervalo |
| --- | --- | ---: | --- | ---: | ---: |
| QEMU 10.2.1, Q35/KVM, OVMF | 3, 18, 18, 12 | 30 | 796, 44, 51 | 2.992 | 75,2 ms |
| VMware Workstation 26.0.1, UEFI | 3, 17, 12, 19 | 31 | 199, 41, 35 | 1.374 | 14,6 ms |

Os dois perfis usaram 1.024 MiB e disco SATA. O QEMU usou E1000 em rede
restrita. O VMware rodou com a rede desativada e setuid disponível. Os logs
desta compilação estão em `build/ci/smp/run-tkh2k3wp/`. Uma execução anterior
do mesmo cenário, antes da cópia dos pixels em palavras de 32 bits, registrou
99,3 ms no QEMU e 24,5 ms no VMware em `build/ci/smp/run-_3_lbthi/`.

O intervalo é medido no guest entre posições sintéticas sucessivas efetivamente
desenhadas no framebuffer. O aceite de 16 ms sob carga permanece aberto.
Os resultados acima correspondem à primeira prova com HTML local. A execução dos demais processos Ring-3 e o
isolamento por contêiner seguem no plano da Etapa 14.

| Artefato | SHA-256 |
| --- | --- |
| ISO de diagnóstico | `84d73882ad6b14467c1ac3d97593f8fa386ff3e9b3318b24b6cae7609a1356d5` |
| Kernel de diagnóstico | `1b86d79cdc59f515b9be4d017a2df214179a46c2c85e3e1afce31e3d1f1e3e61` |
| Kernel padrão (8.105.424 bytes) | `fa0544d72d625701db8b96f42721a68e34fc42e2a8291e771ac52fd6aa4eb67c` |

A ISO padrão da primeira série também passou no teste ACPI S3 com quatro vCPUs no QEMU/TCG.
O guest confirmou quatro CPUs online depois do wake, retornou ao shell na
mesma sessão e preservou os dados gravados em SATA após o reboot a frio.
O log está em `build/ci/stage14-s3.mzcOSb/suspend.boot1.log`.

## Reprodução

A compilação usa os checkouts locais de CapyOS e CapyUI. Rode a sessão nativa
que dá acesso ao KVM e permite o setuid do VMware.

```sh
make smp-desktop-artifact
systemd-run --user --wait --pipe --collect --quiet --setenv=CAPYOS_QEMU_ACCEL=kvm \
  --working-directory="$PWD" python3 tools/scripts/smoke_x64_smp.py \
  --iso build/ci/smp-desktop/ci/CapyOS-Smoke-Media-Player-UEFI.iso --require-desktop
make test layout-audit version-audit audio-selftest
```

## Navegação HTTP sob carga em 13 de dezembro

O servidor de teste entrega 1.200 parágrafos em blocos de 2.048 bytes a cada
35 ms. O QEMU usa encaminhamento restrito do SLIRP até o loopback do host.
O VMware usa E1000 e a rede privada vmnet1. Cada boot começa com um novo
disco SATA, quatro vCPUs e 1.024 MiB. O navegador precisa confirmar o
recebimento de pelo menos 70.000 bytes, a navegação pronta e a apresentação
da página. A página aciona o modo de compatibilidade para documentos grandes.
O teste cobre o caminho de HTTP, sem medir o custo de TLS ou de um site externo.

A primeira tentativa no QEMU gerou uma falta de página em `memcpy` durante
`tcp_recv` no log `run-r163a4_s`. O destino atravessava uma página da pilha
compartilhada depois de `fork`. O kernel agora prepara as páginas de saída
antes de consumir dados do socket e recusa destinos sem permissão.
O teste de host confirma que uma recusa preserva os dados da fila.

A busca por USB passa a ceder a CPU entre lotes de oito barramentos PCI.
O desktop consulta o RTC sem aguardar o fim da atualização do CMOS e
atende o cursor durante a composição a cada 2 ms, quando possível.
Configurações usa os valores em memória durante a pintura. Antes disso,
a leitura de `config.ini` disputava o VFS com a gravação do relatório de
recuperação. O maior intervalo atingiu 296,755 ms no QEMU em `run-5a5v7o3g`
e 1.535,434 ms no VMware em `run-878_j8k6`.

Para repetir a partir do repositório CapyOS, use uma sessão com o compilador
cruzado no PATH e acesso ao KVM e ao VMware. O segundo comando requer a
interface privada vmnet1 configurada no host Linux.

```sh
CAPYOS_QEMU_ACCEL=kvm python3 tools/scripts/smoke_smp_http.py qemu --repeat 3
host_ip=$(ip -o -4 addr show vmnet1 | awk '{split($4, a, "/"); print a[1]; exit}')
python3 tools/scripts/smoke_smp_http.py vmware --vmnet1 "$host_ip" --repeat 3
```

### Série anterior à otimização da pintura

Cada linha corresponde a um log COM1 em `build/ci/smp/<execução>/<provedor>-4/serial.log`.
A distribuição de trabalhos inclui as três ondas de 17 trabalhos do teste
de escalonamento. A carga adicional do desktop vem depois dessas ondas.

| Provedor | Execução | Trabalhos por CPU 0–3 | Migrações | Fatias Ring-3 por AP 1–3 | Posições | Intervalo máximo do cursor (µs) | Fase de pintura máxima (µs) |
| --- | --- | --- | ---: | --- | ---: | ---: | ---: |
| qemu | `run-08utgbr9` | 3, 14, 18, 16 | 34 | 806, 59, 80 | 7382 | 9923 | 64594 |
| qemu | `run-196yrcia` | 3, 18, 18, 12 | 30 | 848, 59, 45 | 7466 | 8111 | 68073 |
| qemu | `run-q_u5n2mi` | 3, 14, 18, 16 | 34 | 787, 90, 77 | 7438 | 8030 | 64698 |
| vmware | `run-ubrjuajt` | 3, 22, 12, 14 | 26 | 825, 81, 58 | 7745 | 9931 | 45242 |
| vmware | `run-q_hjneca` | 3, 14, 12, 22 | 34 | 826, 78, 49 | 7676 | 11241 | 43676 |
| vmware | `run-1sk08ji2` | 3, 11, 13, 24 | 37 | 844, 62, 46 | 7691 | 9925 | 41403 |

Nesta série, o verificador HTTP rejeitava intervalos de 16.000 µs ou mais e exigia o marcador
de navegação antes da apresentação. Os seis logs passaram por esse verificador.
A pintura inclui o processamento de um quadro do desktop e pode atender o
cursor várias vezes. Os picos de pintura nessa série superaram 16 ms. O teste de
cursor sintético não mede a latência física do mouse nem garante 60 quadros
completos por segundo. A carga prolongada e o isolamento por contêiner
continuam pendentes.

Cada imagem inclui o endereço do respectivo servidor de teste no navegador.

| Provedor | SHA-256 da ISO HTTP | SHA-256 do kernel HTTP |
| --- | --- | --- |
| qemu | `5fa334609040df98aebcd85879b10ed8d600bd361a956b224d8e1cf8ef6df6dd` | `87fbf61fe20a580d8d13ada058606f29842f104b5f60615c4a837f1a59147ef1` |
| vmware | `1f76ae9d9a311932ec0603ee8b58d21443b77552daac6481baff1c460e43b04a` | `3a8786e6feb4adf907f7980f12c3bcbe31aaeb99360ad107409fce0b9c510b13` |

O kernel padrão recompilado após as correções tem 8.105.496 bytes e SHA-256
`bc7cc8adcf9647317438b33cf5e90cefd73237fffdf907cfad173fad6cb1f6a9`.
Os seis testes HTTP usaram as imagens instrumentadas da tabela.

### Pintura e transição entre faixas em 13 de dezembro de 2026

O compositor copia grupos de quatro pixels com SSE2 e trata o fim de cada
linha dentro do retângulo alterado. Fora dos cantos arredondados, só percorre
as bordas. O player invalida as regiões de progresso e dos medidores.
O desktop limita a consulta por quadro a 1 kHz e compartilha o intervalo
de 2 ms das consultas de áudio com a pintura. O timer e a tarefa de áudio
continuam independentes. A tarefa recebe um quantum de um tick.

Em `run-ia7d42xl`, o cursor ficou 30.767 µs sem atualização no VMware.
A tarefa de áudio ocupou o BSP por 30.725 µs ao preparar a faixa seguinte.
Em `run-vr0714h4`, a segunda música entrou na fila após o pedido inicial
e o intervalo chegou a 31.129 µs. O player agora informa o identificador
da reprodução tanto ao iniciar quanto ao adicionar uma faixa durante a
reprodução. A sequência original do teste foi mantida.

Quando há sucessora e o dispositivo exige preenchimento ao final, o motor
libera o PCM concluído e mantém o anel DMA com silêncio por até duas voltas
(aproximadamente 683 ms a 48 kHz). A próxima faixa aproveita o anel saudável
sem reconfigurar o codec. O prazo expira mesmo se o próximo arquivo falhar.
O log do VMware registrou uma abertura de fluxo PulseAudio por execução final.

O teste HTTP agora exige **ambas** as medidas abaixo de 16.000 µs. Cada
inicialização concluiu 51 trabalhos de kernel, executou tarefas Ring-3 nos
três APs e apresentou a página e as duas faixas. Os tempos são máximos
observados no guest, em microssegundos.

| Ambiente | Execução | Trabalhos CPU 0–3 | Migrações | Fatias Ring-3 AP 1–3 | Intervalo do cursor | Pintura |
| --- | --- | --- | ---: | --- | ---: | ---: |
| QEMU | `run-32os_3x5` | 3, 18, 18, 12 | 30 | 750, 166, 296 | 10033 | 8988 |
| QEMU | `run-zv5bgkdl` | 3, 14, 18, 16 | 34 | 785, 169, 252 | 10563 | 8152 |
| QEMU | `run-ipjbe2sy` | 3, 14, 18, 16 | 34 | 735, 169, 296 | 10494 | 13554 |
| VMware | `run-erevaw4b` | 3, 14, 14, 20 | 34 | 969, 106, 186 | 4348 | 6811 |
| VMware | `run-ffc5s181` | 3, 18, 12, 18 | 30 | 847, 191, 234 | 4581 | 6573 |
| VMware | `run-2mpir7z1` | 3, 18, 12, 18 | 30 | 811, 216, 242 | 4450 | 6151 |

| Ambiente | SHA-256 da ISO HTTP | SHA-256 do kernel HTTP |
| --- | --- | --- |
| QEMU | `87ad1645d2a5ca63e43aa070b36343774b936526b312111df4a33a082ba0e0bc` | `7cec3a5d960573af5362d7987b40aab2e8f3f3fc44f51b30f9941ecaeda6aa78` |
| VMware | `d4bec794489befc8a022fa2b7d09cbae0334a7e0a5c34227de04c8870a34890e` | `75ef73b1efffbb0305dbb4e8dab4a3306dbe4a16565d44b12777b6caec95f4f2` |

A abertura do conjunto de aplicativos levou até 91.829 µs no VMware,
com atualizações intermediárias do cursor. A página acionou o modo de
compatibilidade para documentos grandes. O teste não certifica latência
física de entrada, 60 FPS sustentados nem desempenho em sites externos.

### Verificações locais da série final

Passaram os testes unitários do CapyOS, as auditorias de layout e versão,
a compilação x86-64 completa e `make validate lint-desktop-session` do CapyUI.
Com ASan e UBSan passaram os 38 testes do compositor e `audio-selftest`,
incluindo troca sem reinício do DMA, identificador de reprodução obsoleto e
expiração sem faixa sucessora. O kernel padrão tem 8.105.760 bytes e SHA-256
`66f776e43529c287b664f8db45f966384590e34dd256ba461609b183f94eb513`.
