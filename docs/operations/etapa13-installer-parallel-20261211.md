# Aceite da Etapa 13 do instalador

Validação local concluída em 2026-12-11. O perfil Full foi instalado e
provisionado no primeiro boot em QEMU e VMware. As execuções usaram discos
descartáveis e imagens de teste com um repositório e uma autoridade TLS locais.
A cadeia de publicação da release usa suas próprias chaves e artefatos.

## ASan, UBSan e desempenho

```sh
make test test-capypkg test-capypkg-parallel test-capyai-model-parallel layout-audit version-audit
```

A suíte verificou a instalação de pacotes, a rejeição de payloads com digest
inválido, a retomada do modelo só com os chunks faltantes e a atualização parcial
da fila. O teste do painel verificou que um quadro idêntico não escreve no
framebuffer e que a atualização do progresso escreve nas células modificadas.

O teste do pool usou oito itens com atraso simulado de 250 ms entre o envio da
requisição e o primeiro byte da resposta. O pool e o parser HTTP reais baixaram
e verificaram os oito itens nas duas execuções. O relógio era simulado e as
operações TCP/TLS eram fornecidas pelo fixture.

| Execução | Tempo simulado |
| --- | ---: |
| Um download por vez | 2.018,3 ms |
| Quatro workers | 504,8 ms |
| Ganho | **4,00×** |

## QEMU

```sh
make smoke-x64-qemu-parallel-install
make smoke-x64-qemu-capyai-parallel
```

QEMU x86-64 com Q35/TCG, OVMF UEFI, 1.024 MiB de RAM, disco SATA e E1000 com
rede restrita e encaminhamento para o servidor local.

- **Pacotes, run `38403`.** Dez pacotes foram instalados e o pico foi de quatro
  transferências HTTPS. O servidor interrompeu o primeiro download aos 32.768
  bytes e retornou HTTP 503 nas duas tentativas seguintes. Na quarta tentativa,
  o servidor registrou `Range: bytes=32768-` e respondeu HTTP 206. O fixture
  verificou as esperas de pelo menos 1, 2 e 4 segundos e a persistência após reboot.
- **CapyAI, run `33971`.** O primeiro boot instalou quatro pacotes de teste e
  verificou os 149 chunks, com pico de quatro transferências. O fixture serviu
  147 chunks por HTTPS e incluiu dois no ISO. A interrupção de um chunk levou
  à retomada em `Range: bytes=98317-`. O smoke confirmou login e persistência
  depois de reiniciar.

## VMware Workstation

```sh
make smoke-x64-vmware-installer-parallel
```

VMware Workstation 26.0.1, build 25688693, em sessão Linux com execução setuid
permitida. A VM usou firmware UEFI, dois vCPUs, 1.024 MiB de RAM, discos SATA
e E1000 em rede host-only.

O run `42525` instalou quatro pacotes de teste e verificou os 149 chunks
(147 via HTTPS e dois no ISO), com pico de quatro transferências e retomada em
`Range: bytes=98317-`. O reboot a frio confirmou a persistência. O disco alvo
foi modificado e o disco de guarda e o ISO conservaram seus hashes.

A regressão de encerramento foi validada em uma VM descartável separada
(`c994bb2c65df`), com o kernel corrigido, NVMe, E1000e, dois vCPUs, 4 GiB
de RAM e HDA. Três ciclos de abertura do navegador, saída e reentrada no desktop
foram seguidos de desligamento iniciado pelo guest, sem o erro de CPU
desabilitada. A correção permite que a última tarefa aguarde com interrupções
habilitadas e protege o encerramento do compositor contra reutilização de IDs.

## Capturas do framebuffer

As capturas de pacotes mostram quatro workers ativos. As capturas do CapyAI
mostram um chunk aguardando retomada enquanto outros três continuam baixando.

| Hypervisor | Pacotes no primeiro boot | Chunks do CapyAI |
| --- | --- | --- |
| QEMU | [Pacotes](../screenshots/etapa13/qemu-pacotes.png) | [CapyAI](../screenshots/etapa13/qemu-capyai.png) |
| VMware | [Pacotes](../screenshots/etapa13/vmware-pacotes.png) | [CapyAI](../screenshots/etapa13/vmware-capyai.png) |

## Identidade dos artefatos de teste

| Execução | Artefato | SHA-256 |
| --- | --- | --- |
| QEMU `38403` | ISO do fixture de pacotes | `37a442ba3b0014a3bed3634e567959a187189ce9d46e3e8b9cce58ac43034131` |
| QEMU `33971` | ISO do fixture CapyAI | `93a03c46f3c1f9c93811a231a09a2d6b6a72b2dfff87ad4da1aac09b6ce54c88` |
| VMware `42525` | ISO do fixture CapyAI | `46b3d1198677aa9e36a9ddd69153536b4e8d3a914ed91ea5b2b66247e172659f` |
| VMware `42525` | UART do primeiro boot | `74f66a02af4d9c24b6238656623e9af8d25b13bfe09b7430f9762859d6cb5624` |
| VMware `c994bb2c65df` | Kernel corrigido para o teste de encerramento | `edd81b0c628b6406beacc222681844e6b774a84270e9e037e2bd8558bbaf42dd` |
